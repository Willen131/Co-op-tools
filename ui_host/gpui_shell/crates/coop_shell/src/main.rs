// Purpose: Runnable GPUI host entrypoint for CoopTools_GpuiShell.
// Entry: main() supports GUI launch, --probe-diagnostics, --smoke-render, --theme/mode/lang/route.
// Scope: L5 ui_host/gpui_shell executable with portable sandbox isolation (--portable-dir).
// Ownership: Process lifecycle, explicit GPU diagnostics, and GPUI App bootstrap.
// Thread: UI-Thread (GPUI main loop).
// Failure: Reject incomplete launch arguments and report window creation failure to the host.

#![cfg_attr(not(test), windows_subsystem = "windows")]

use coop_gpui_shell::host_events::{enable_lifecycle_trace, lifecycle, Event, Events};
use coop_gpui_shell::standby;
use coop_gpui_shell::views::{self, AuxiliarySurfaceKind};
use coop_gpui_shell::{enable_sandbox_trace, trace};
use std::path::PathBuf;
use std::time::Duration;

use coop_gpui_shell::assets::CoopAssets;
use coop_gpui_shell::catalog::ShellRoute;
use coop_gpui_shell::shell_view::{CoopShellView, ShellLaunchConfig};
use coop_gpui_shell::theme::{ColorSchemeMode, ThemeVariant};
use coop_gpui_shell::win32_host::{
    build_main_window_options, collect_diagnostics, probe_gpu_and_configure_warp,
};
use gpui_kit::AppContext as _;

fn flag_value(args: &[String], prefix: &str) -> Option<String> {
    let mut args = args.iter();
    let eq = format!("{prefix}=");
    while let Some(arg) = args.next() {
        let value = if let Some(val) = arg.strip_prefix(&eq) {
            val.to_string()
        } else if arg == prefix {
            args.next().cloned().unwrap_or_default()
        } else {
            continue;
        };
        if value.trim().is_empty() || value.starts_with("--") {
            invalid(prefix);
        }
        return Some(value);
    }
    None
}

fn invalid(message: &str) -> ! {
    eprintln!("Invalid launch: {message}");
    std::process::exit(2)
}

fn valid_kernel_name(path: &str) -> bool {
    let base = coop_gpui_shell::kernel_ipc::DEFAULT_KERNEL_PIPE;
    path == base
        || path
            .strip_prefix(base)
            .and_then(|tail| tail.strip_prefix(".Test."))
            .is_some_and(|id| {
                (1..=10).contains(&id.len()) && id.bytes().all(|c| c.is_ascii_digit())
            })
}

fn install_panic_diagnostics(dir: &std::path::Path) {
    use std::io::Write;

    if std::env::var("COOP_GPUI_PANIC_TRACE").as_deref() != Ok("1")
        || !dir.join("portable.flag").is_file()
    {
        return;
    }
    let path = dir.join(format!("gpui-panic-{}.log", std::process::id()));
    enable_lifecycle_trace(dir);
    lifecycle("starting");
    std::panic::set_hook(Box::new(move |info| {
        // Panic payloads may contain IPC data. Keep only the source basename and
        // numbered symbol frames, excluding paths from compiler debug information.
        let Ok(mut out) = std::fs::OpenOptions::new()
            .create(true)
            .append(true)
            .open(&path)
        else {
            return;
        };
        if let Some(loc) = info.location() {
            let file = loc.file().rsplit(['/', '\\']).next().unwrap_or("unknown");
            let _ = writeln!(out, "panic {file}:{}:{}", loc.line(), loc.column());
        }
        let stack = std::backtrace::Backtrace::force_capture().to_string();
        for frame in stack.lines().map(str::trim_start) {
            if frame
                .split_once(':')
                .is_some_and(|(n, _)| n.parse::<usize>().is_ok())
            {
                let _ = writeln!(out, "{frame}");
            }
        }
    }));
}

// Record milestones in memory. Only a portable diagnostic run writes a file,
// after GPUI has completed the first draw and registered its window handle.
#[derive(Clone, Default)]
struct StartupTrace(Option<std::rc::Rc<StartupSamples>>);

struct StartupSamples {
    path: PathBuf,
    process_age: Option<Duration>,
    start: std::time::Instant,
    marks: std::cell::RefCell<Vec<(&'static str, Duration)>>,
}

impl StartupTrace {
    fn new(dir: Option<&std::path::Path>) -> Self {
        if std::env::var("COOP_GPUI_STARTUP_TRACE").as_deref() != Ok("1") {
            return Self::default();
        }
        let Some(dir) = dir.filter(|dir| {
            dir.is_absolute()
                && std::env::current_exe().is_ok_and(|exe| exe.parent() == Some(*dir))
                && dir.join("portable.flag").is_file()
        }) else {
            return Self::default();
        };
        Self(Some(std::rc::Rc::new(StartupSamples {
            path: dir.join(format!("gpui-startup-{}.log", std::process::id())),
            process_age: process_age(),
            start: std::time::Instant::now(),
            marks: Default::default(),
        })))
    }

    fn mark(&self, name: &'static str) {
        if let Some(samples) = &self.0 {
            samples
                .marks
                .borrow_mut()
                .push((name, samples.start.elapsed()));
        }
    }

    fn finish(self) {
        use std::io::Write;
        self.mark("first_draw");
        if let Some(samples) = self.0 {
            if let Ok(mut out) = std::fs::File::create_new(&samples.path) {
                if let Some(age) = samples.process_age {
                    let _ = writeln!(out, "process_to_trace_us={}", age.as_micros());
                }
                for (name, elapsed) in samples.marks.borrow().iter() {
                    let _ = writeln!(out, "{name}_us={}", elapsed.as_micros());
                }
            }
        }
    }
}

// Includes loader, CRT, initial argument parsing and the portable trace gate.
// This single wall-clock estimate is separate from the monotonic stage times.
fn process_age() -> Option<Duration> {
    use windows::Win32::Foundation::FILETIME;
    use windows::Win32::System::SystemInformation::GetSystemTimePreciseAsFileTime;
    use windows::Win32::System::Threading::{GetCurrentProcess, GetProcessTimes};

    let ticks = |t: FILETIME| (u64::from(t.dwHighDateTime) << 32) | u64::from(t.dwLowDateTime);
    let [mut created, mut exit, mut kernel, mut user] = [FILETIME::default(); 4];
    unsafe {
        GetProcessTimes(
            GetCurrentProcess(),
            &mut created,
            &mut exit,
            &mut kernel,
            &mut user,
        )
        .ok()?;
        let age = ticks(GetSystemTimePreciseAsFileTime()).checked_sub(ticks(created))?;
        Some(Duration::from_micros(age / 10))
    }
}

fn initial_surface(args: &[String]) -> Option<String> {
    flag_value(args, "--surface")
        .or_else(|| flag_value(args, "--view"))
        .filter(|name| name != "home")
}

fn quit_after_close(home_closed: bool, warm: bool, home_hidden: bool, remaining: usize) -> bool {
    home_closed || (!warm && home_hidden && remaining <= 1)
}

#[test]
fn low_memory_close_exits_with_residents_but_sweep_keeps_visible_home() {
    assert!(quit_after_close(true, false, false, 3));
    assert!(!quit_after_close(false, false, false, 1));
    assert!(!quit_after_close(false, false, true, 2));
    assert!(quit_after_close(false, false, true, 1));
    assert!(!quit_after_close(false, true, true, 1));
}

#[test]
fn standalone_and_host_launch_routes() {
    for (args, expected) in [
        (vec!["--route", "settings"], None),
        (
            vec!["--view", "home", "--warm-standby", "--start-hidden"],
            None,
        ),
        (vec!["--view", "home", "--surface=search"], Some("search")),
        (vec!["--view=clipboard"], Some("clipboard")),
        (vec!["--surface", "ocr"], Some("ocr")),
    ] {
        let args = args.into_iter().map(String::from).collect::<Vec<_>>();
        let surface = initial_surface(&args);
        assert_eq!(surface.as_deref(), expected);
        if let Some(name) = surface {
            assert!(AuxiliarySurfaceKind::parse(&name)
                .and_then(|kind| kind.opener())
                .is_some());
        }
    }
}

#[cfg(windows)]
fn harden_dll_search_path() {
    const LOAD_LIBRARY_SEARCH_SYSTEM32: u32 = 0x0000_0800;
    #[link(name = "kernel32")]
    extern "system" {
        fn SetDefaultDllDirectories(directory_flags: u32) -> i32;
    }
    unsafe {
        let _ = SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    }
}

#[cfg(not(windows))]
fn harden_dll_search_path() {}

// Capture at the first main statement, before validation or GPU setup. Only a
// portable acceptance run emits the receipt; it cannot select an output path.
#[link(name = "kernel32")]
extern "system" {
    fn QueryPerformanceCounter(value: *mut i64) -> i32;
    fn QueryPerformanceFrequency(value: *mut i64) -> i32;
}

fn main_entry_qpc() -> i64 {
    let mut qpc = 0;
    if unsafe { QueryPerformanceCounter(&mut qpc) } == 0 { 0 } else { qpc }
}

fn record_cold_entry(dir: Option<&std::path::Path>, entry: i64) {
    use std::io::Write;
    use windows::Win32::Foundation::FILETIME;
    use windows::Win32::System::Threading::{GetCurrentProcess, GetProcessTimes};
    if std::env::var("COOP_GPUI_ENTRY_RECEIPT").as_deref() != Ok("1") || entry <= 0 {
        return;
    }
    let Some(dir) = dir.filter(|p| p.is_absolute() && p.join("portable.flag").is_file()
        && std::env::current_exe().is_ok_and(|exe| exe.parent() == Some(*p))) else { return };
    let [mut born, mut exit, mut kernel, mut user] = [FILETIME::default(); 4];
    let mut frequency = 0;
    if unsafe { GetProcessTimes(GetCurrentProcess(), &mut born, &mut exit, &mut kernel, &mut user) }.is_err()
        || unsafe { QueryPerformanceFrequency(&mut frequency) } == 0 || frequency <= 0 { return; }
    let created = (u64::from(born.dwHighDateTime) << 32) | u64::from(born.dwLowDateTime);
    let pid = std::process::id();
    if let Ok(mut file) = std::fs::File::create_new(dir.join(format!("gpui-entry-{pid}.txt"))) {
        let _ = write!(file, "pid={pid}\ncreation_100ns={created}\nentry_qpc={entry}\nqpc_frequency={frequency}\n");
    }
}

fn main() {
    let entry_qpc = main_entry_qpc();
    harden_dll_search_path();
    // On Windows each fresh args() parses the entire command line again.
    let args: Vec<_> = std::env::args().skip(1).collect();
    let parse_flag_value = |prefix: &str| flag_value(&args, prefix);
    let has_flag = |flag: &str| args.iter().any(|arg| arg == flag);
    let host_pid = parse_flag_value("--host-pid").map(|p| {
        p.parse::<u32>()
            .ok()
            .filter(|n| *n > 0)
            .unwrap_or_else(|| invalid("host pid"))
    });
    let portable_dir = parse_flag_value("--portable-dir").map(PathBuf::from);
    record_cold_entry(portable_dir.as_deref(), entry_qpc);
    let timing = StartupTrace::new(portable_dir.as_deref());
    if let Some(dir) = &portable_dir {
        install_panic_diagnostics(dir);
    }
    let data_dir = parse_flag_value("--data-dir").map(PathBuf::from);
    let kernel = parse_flag_value("--kernel-pipe");
    let event_pipe = parse_flag_value("--event-pipe");
    let surface = initial_surface(&args);
    let initial_kind = surface.as_deref().and_then(AuxiliarySurfaceKind::parse);
    let smoke_render = has_flag("--smoke-render");
    let start_hidden = has_flag("--start-hidden");
    let warm = has_flag("--warm-standby") && host_pid.is_some() && !smoke_render;
    if start_hidden && host_pid.is_none() && !smoke_render {
        invalid("hidden launch requires a host");
    }
    if smoke_render {
        if !portable_dir
            .as_ref()
            .is_some_and(|dir| dir.join("portable.flag").is_file())
        {
            invalid("smoke requires --portable-dir with portable.flag");
        }
        if surface.is_some() && initial_kind.is_none() {
            invalid("unknown smoke surface");
        }
    }
    let diagnostic = portable_dir.as_deref().is_some_and(enable_sandbox_trace);
    if data_dir.as_ref().is_some_and(|p| !p.is_absolute()) {
        invalid("absolute data-dir required")
    }
    if let (Some(dir), Some(data)) = (&portable_dir, &data_dir) {
        if dir.join("data") != *data || !dir.join("portable.flag").is_file() {
            invalid("portable data-dir mismatch")
        }
    }
    timing.mark("validated");
    let events = match (host_pid, event_pipe) {
        (Some(pid), Some(path))
            if path == format!(r"\\.\pipe\CoopTools.Events.v1.{pid}")
                && kernel.as_ref().is_some_and(|k| valid_kernel_name(k))
                && data_dir.is_some() =>
        {
            if let Some(dir) = data_dir.as_ref().filter(|_| diagnostic) {
                trace(&format!("host={pid} data={}", dir.display()));
            }
            Some(Events::start(pid, path).unwrap_or_else(|e| invalid(&e.to_string())))
        }
        (None, None)
            if kernel.is_none()
                && !has_flag("--host-pid")
                && !has_flag("--event-pipe")
                && !has_flag("--kernel-pipe") =>
        {
            None
        }
        _ => invalid("incomplete host arguments"),
    };

    if warm {
        if let Some(dir) = portable_dir.as_deref() { gpui_windows::focus_trace::enable_for_private_probe(dir); }
    }
    timing.mark("events");

    // gpui-pre-d3d11 0.3.16 creates its own factory and selects a working
    // adapter. It does not consume GPUI_WINDOWS_USE_WARP or this report.
    if has_flag("--probe-diagnostics") {
        let (gpu_adapter, warp_applied) = probe_gpu_and_configure_warp();
        let diag = collect_diagnostics(gpu_adapter, warp_applied);
        if let Ok(json) = serde_json::to_string_pretty(&diag) {
            println!("{json}");
        }
        return;
    }

    let variant = parse_flag_value("--theme").map(|s| ThemeVariant::from_id(&s));
    let color_mode = parse_flag_value("--mode").map(|s| ColorSchemeMode::from_id(&s));
    let language = parse_flag_value("--lang");
    let route = parse_flag_value("--route")
        .map(|s| ShellRoute::from_arg(&s))
        .unwrap_or(ShellRoute::Home);
    let pipe_override = kernel.or_else(|| parse_flag_value("--pipe"));

    let launch_cfg = ShellLaunchConfig {
        variant,
        color_mode,
        language,
        initial_route: route,
        portable_dir,
        host_pid,
        data_dir,
        pipe_override,
    };

    timing.mark("launch_config");
    let app = gpui_kit::application();
    timing.mark("platform");
    let assets = CoopAssets::new();
    timing.mark("assets");
    app.with_assets(assets).run(move |cx| {
        timing.mark("run");
        if warm && start_hidden {
            // Preheat only the normal resident shell bootstrap, before any product HWND.
            // Visible cold starts retain their original path and first-frame clock.
            lifecycle("ime-thread-prewarm-begin");
            lifecycle(gpui_windows::ime_prewarm::prepare_current_ui_thread(lifecycle));
        }
        coop_gpui_shell::typography::init_shell_kit(cx);
        timing.mark("kit_init");
        let mounted = initial_kind.is_some() || start_hidden;
        let opts = build_main_window_options(!smoke_render && !mounted, cx);
        standby::configure(host_pid.is_some(), warm, &opts, cx);
        standby::bind_events(events.clone(), cx);
        timing.mark("open_request");
        let view_timing = timing.clone();
        let task = gpui_kit::open_window(opts, cx, move |window, cx| {
            view_timing.mark("native_window");
            standby::install_home_handler(window, cx);
            let view = cx.new(|cx| CoopShellView::new_with_config(launch_cfg, window, cx));
            view_timing.mark("view");
            view
        });
        cx.spawn(async move |cx| {
            let (handle, shell) = task.await.unwrap_or_else(|err| {
                lifecycle("open-failed");
                eprintln!("GPUI open_window failed: {err:?}");
                gpui_windows::ime_prewarm::release_current_ui_thread();
                std::process::exit(1);
            });
            timing.finish();
            lifecycle(if mounted { "home-mounted-hidden" } else { "home-mounted" });
            if warm && start_hidden && gpui_windows::focus_trace::private_ime_enabled() {
                let target = cx.update(|cx| handle.update(cx, |_, window, _| {
                    gpui_windows::focus_trace::private_ime_target(window)
                }).ok().flatten());
                // No GPUI borrow survives across IMM/User32 calls.
                if !gpui_windows::focus_trace::run_private_ime_probe(target) {
                    gpui_windows::ime_prewarm::release_current_ui_thread();
                    std::process::exit(1);
                }
            }
            if smoke_render {
                let shared = cx.update(|cx| shell.read(cx).shared_context());
                if let Some(kind) = initial_kind {
                    cx.update(|cx| kind.show(shared.clone(), cx));
                }
                // GPUI registers the window handle after drawing its first frame.
                for _ in 0..100 {
                    let drawn = cx.update(|cx| {
                        let target = match initial_kind {
                            Some(kind) => kind.window(cx),
                            None => Some(handle),
                        };
                        target.is_some_and(|target| {
                            target.update(cx, |_, window, _| window.refresh()).is_ok()
                        })
                    });
                    if drawn {
                        println!(
                            "SMOKE_RENDER_OK theme={} mode={} lang={} route={} surface={}",
                            shared.variant.id(),
                            shared.color_mode.id(),
                            shared.i18n.code(),
                            route.id(),
                            surface.as_deref().unwrap_or("home"),
                        );
                        cx.update(|cx| cx.quit());
                        return;
                    }
                    cx.background_executor()
                        .timer(Duration::from_millis(30))
                        .await;
                }
                eprintln!("GPUI failed to draw {surface:?}");
                gpui_windows::ime_prewarm::release_current_ui_thread();
                std::process::exit(1);
            }

            // An auxiliary-only launch keeps home hidden until an explicit show home.
            let hidden = std::rc::Rc::new(std::cell::Cell::new(mounted));
            let _ = cx.update(|cx| {
                let hidden = hidden.clone();
                cx.on_window_closed(move |cx, id| {
                    let home_closed = id == handle.window_id();
                    if quit_after_close(
                        home_closed,
                        standby::enabled(cx),
                        hidden.get() && standby::home_is_hidden(handle.window_id(), cx),
                        cx.windows().len(),
                    ) {
                        lifecycle(if home_closed { "home-closed" } else { "last-auxiliary-closed" });
                        cx.quit();
                    }
                })
                .detach();
                if diagnostic && events.is_some() {
                    shell.read(cx).host_probe();
                }
            });

            let mut initial = surface.filter(|_| !start_hidden).map(Event::Show);
            // Queue a requested surface before allocating any standby windows.
            if warm {
                if let (Some(kind), Some(Event::Show(_))) = (initial_kind, initial.as_ref()) {
                    trace(&format!("show {}", kind.id()));
                    cx.update(|cx| {
                        let ctx = shell.read(cx).shared_context();
                        gpui_kit::App::defer(cx, move |cx| kind.show(ctx, cx));
                    });
                    initial = None;
                }
                cx.update(|cx| {
                    let shared = shell.read(cx).shared_context();
                    if shared.settings.destroy_ui {
                        standby::set_enabled(false, cx);
                    } else {
                        let first = if start_hidden { None } else { initial_kind };
                        standby::prewarm(shared, first, cx);
                    }
                });
            }
            loop {
                let event = if let Some(first) = initial.take() {
                    first
                } else if let Some(events) = &events {
                    events.next().await
                } else {
                    break;
                };
                if !matches!(event, Event::Trim | Event::Quit) {
                    cx.update(standby::note_request);
                }
                let name = match event {
                    Event::Quit => {
                        trace("quit");
                        cx.update(|cx| cx.quit());
                        break;
                    }
                    Event::Trim => {
                        cx.update(standby::trim_from_host);
                        continue;
                    }
                    Event::Hotkeys { live, conflict } => {
                        cx.update(|cx| {
                            shell.update(cx, |this, cx| {
                                this.reload_hotkeys(live.as_deref(), conflict, cx)
                            })
                        });
                        continue;
                    }
                    Event::Ocr(path) => {
                        trace("show ocr");
                        cx.update(|cx| {
                            let ctx = shell.read(cx).shared_context();
                            gpui_kit::App::defer(cx, move |cx| {
                                views::ocr::open_ocr(ctx, Some(path), cx)
                            });
                        });
                        continue;
                    }
                    Event::Translation(value) => {
                        cx.update(|cx| {
                            let ctx = shell.read(cx).shared_context();
                            gpui_kit::App::defer(cx, move |cx| views::translator::open_selection(ctx, Some(value), cx));
                        });
                        continue;
                    }
                    Event::QuickLook(path) => {
                        cx.update(|cx| {
                            let ctx = shell.read(cx).shared_context();
                            views::quicklook::open_quicklook_for_path(ctx, path, cx);
                        });
                        continue;
                    }
                    Event::Show(name) if name == "phrases" => {
                        cx.update(|cx| {
                            let ctx = shell.read(cx).shared_context();
                            gpui_kit::App::defer(cx, move |cx| views::clipboard::open_phrases(ctx, cx));
                        });
                        continue;
                    }
                    Event::Show(name) => name,
                };
                trace(&format!("show {name}"));
                let _ = cx.update(|cx| {
                    if let Some(kind) = AuxiliarySurfaceKind::parse(&name) {
                        let ctx = shell.read(cx).shared_context();
                        gpui_kit::App::defer(cx, move |cx| kind.show(ctx, cx));
                        return;
                    }
                    let activation = handle.update(cx, |_, window, cx| {
                        let unavailable = (name != "home").then_some(name.as_str());
                        shell.update(cx, |this, cx| this.show_home(unavailable, window, cx));
                        // GPUI applies the initial hidden placement and restores iconic
                        // windows in its activation task. A second, synchronous restore
                        // lets that task undo a subsequent minimize.
                        let already_active = name == "palette"
                            && !hidden.get()
                            && window.is_visible()
                            && window.is_window_active();
                        views::reveal(window, cx, !already_active);
                    });
                    if activation.is_ok() {
                        lifecycle("home-revealed");
                        hidden.set(false);
                    } else {
                        trace(&format!("failed to request activation for {name}"));
                    }
                });
            }
        })
        .detach();
    });
}
