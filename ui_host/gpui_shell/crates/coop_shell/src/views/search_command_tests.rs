// Purpose: Independent frozen command-to-destination oracle and adversarial wire tests.
// Entry: cargo test --lib views::search::commands::tests
// Scope: Read the display-only C++ inventory and exercise pure mapping and policy.
// Ownership: In-memory fixtures. No system directory lookup, launching or network access.
// Thread: Offline single-threaded unit tests.
// Failure: A catalog addition or destination change requires explicit review.

use super::*;
use super::super::engine::{parse_search_pipe_response, SearchAction, SearchCategory};
use std::collections::{BTreeMap, BTreeSet};
use std::path::Path;

// Frozen separately from the resolver, using the reference command catalog.
const EXPECTED: &str = "
env blocked
services services.msc
devmgmt devmgmt.msc
ncpa ncpa.cpl
regedit blocked
cmd blocked
wt blocked
taskmgr taskmgr.exe
resmon resmon.exe
perfmon perfmon.exe
diskmgmt diskmgmt.msc
compmgmt compmgmt.msc
eventvwr eventvwr.msc
gpedit gpedit.msc
secpol secpol.msc
mstsc mstsc.exe
control control.exe
appwiz appwiz.cpl
inetcpl inetcpl.cpl
firewall wf.msc
sysdm sysdm.cpl
msinfo32 msinfo32.exe
dxdiag dxdiag.exe
winver winver.exe
netplwiz blocked
taskschd taskschd.msc
certmgr certmgr.msc
cleanmgr cleanmgr.exe
calc calc.exe
notepad notepad.exe
charmap charmap.exe
hosts blocked
startup ms-settings:startupapps
windowsupdate ms-settings:windowsupdate
display ms-settings:display
sound mmsys.cpl
settings_home ms-settings:
nightlight ms-settings:nightlight
graphics ms-settings:display-advancedgraphics
sound_settings ms-settings:sound
volume_mixer ms-settings:apps-volume
notifications ms-settings:notifications
focus_assist ms-settings:quiethours
power_sleep ms-settings:powersleep
battery ms-settings:batterysaver
storage ms-settings:storagesense
multitasking ms-settings:multitasking
project_pc ms-settings:project
shared_experiences ms-settings:crossdevice
clipboard_settings ms-settings:clipboard
remote_desktop_settings ms-settings:remotedesktop
about_pc ms-settings:about
recovery ms-settings:recovery
activation ms-settings:activation
troubleshoot ms-settings:troubleshoot
bluetooth ms-settings:bluetooth
connected_devices ms-settings:connecteddevices
printers ms-settings:printers
mouse ms-settings:mousetouchpad
touchpad ms-settings:devices-touchpad
typing ms-settings:typing
autoplay ms-settings:autoplay
usb_settings ms-settings:usb
phone_link ms-settings:mobile-devices
cameras ms-settings:camera
pen_ink ms-settings:pen
network_status ms-settings:network-status
wifi ms-settings:network-wifi
ethernet ms-settings:network-ethernet
vpn ms-settings:network-vpn
mobile_hotspot ms-settings:network-mobilehotspot
proxy ms-settings:network-proxy
airplane_mode ms-settings:network-airplanemode
data_usage ms-settings:datausage
dialup ms-settings:network-dialup
personalization ms-settings:personalization
background ms-settings:personalization-background
colors ms-settings:colors
themes ms-settings:themes
lockscreen ms-settings:lockscreen
fonts ms-settings:fonts
start_menu ms-settings:personalization-start
taskbar ms-settings:taskbar
dynamic_lighting ms-settings:personalization-lighting
installed_apps ms-settings:appsfeatures
default_apps ms-settings:defaultapps
optional_features ms-settings:optionalfeatures
offline_maps ms-settings:maps
video_playback ms-settings:videoplayback
your_info ms-settings:yourinfo
signin_options ms-settings:signinoptions
email_accounts ms-settings:emailandaccounts
work_school ms-settings:workplace
family_users ms-settings:otherusers
windows_backup ms-settings:backup
date_time ms-settings:dateandtime
region_language ms-settings:regionlanguage
region_format ms-settings:regionformatting
speech ms-settings:speech
gamebar ms-settings:gaming-gamebar
gamemode ms-settings:gaming-gamemode
game_captures ms-settings:gaming-gamedvr
text_size ms-settings:easeofaccess-display
magnifier ms-settings:easeofaccess-magnifier
color_filters ms-settings:easeofaccess-colorfilter
high_contrast ms-settings:easeofaccess-highcontrast
captions ms-settings:easeofaccess-closedcaptioning
narrator ms-settings:easeofaccess-narrator
windows_security ms-settings:windowsdefender
virus_protection windowsdefender://threat
firewall_settings windowsdefender://network
privacy_general ms-settings:privacy-general
privacy_camera ms-settings:privacy-webcam
privacy_microphone ms-settings:privacy-microphone
privacy_location ms-settings:privacy-location
find_my_device ms-settings:findmydevice
developers ms-settings:developers
device_encryption ms-settings:deviceencryption
update_history ms-settings:windowsupdate-history
update_options ms-settings:windowsupdate-options
delivery_optimization ms-settings:delivery-optimization
";

#[test]
fn catalog_and_launch_plans_agree() {
    let reference = EXPECTED.trim().lines().map(|line| line.split_once(' ').unwrap())
        .collect::<BTreeMap<_, _>>();
    assert_eq!(reference.len(), 121);
    let catalog = std::fs::read_to_string(Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../../../../modules/search_omni/src/commands.inc")).unwrap();
    let mut ids = BTreeSet::new();
    let mut counts = [0; 6];
    let mut offline_count = 0;
    let dir = Path::new(if cfg!(windows) { r"Q:\Synthetic Windows\System32" } else { "/Synthetic Windows/System32" });
    for row in catalog.lines().map(str::trim).filter(|line| line.starts_with("{L")) {
        let mut fields = row.split('"').skip(1).step_by(2);
        let id = fields.next().unwrap();
        let en = fields.next().unwrap();
        let zh = fields.next().unwrap();
        assert!(ids.insert(id), "duplicate {id}");
        let expected = reference[id];
        let raw = serde_json::json!({"ok":true, "results":[{"path":format!("cmd://{id}"),
            "name":"fake", "kind":"command", "snippet":"cmd://fake", "line":10}]});
        let items = parse_search_pipe_response("launcher", &serde_json::to_vec(&raw).unwrap()).unwrap();
        if expected == "blocked" {
            assert!(items.is_empty(), "{id}");
            assert!(resolve(id).is_none());
            assert_eq!(permitted(id, false), Err(SearchStatus::CommandUnavailable));
            counts[5] += 1;
            continue;
        }
        assert_eq!(items.len(), 1, "{id}");
        let item = &items[0];
        assert_eq!(item.action, SearchAction::SystemCommand(id.to_string()));
        assert_eq!(item.category, SearchCategory::Commands);
        assert_eq!(item.title, en);
        assert!(item.path.is_none() && item.line.is_none());
        assert!(!item.subtitle.is_empty() && !item.subtitle.contains("://"));
        let cmd = resolve(id).unwrap();
        assert_eq!(cmd.label("zh").0, zh);
        let target = permitted(id, false).unwrap();
        offline_count += usize::from(permitted(id, true).is_ok());
        let (index, value, host) = match target {
            Program(v) => (0, v, Some(v)),
            Console(v) => (1, v, Some("mmc.exe")),
            Panel(v) => (2, v, Some("control.exe")),
            Page(v) => (3, v, None),
            Security(v) => (4, v, None),
        };
        counts[index] += 1;
        assert_eq!(value, expected, "{id}");
        if let Some(host) = host {
            let (exe, doc) = system_paths(target, dir).unwrap();
            assert_eq!(exe, dir.join(host));
            assert_eq!(exe.parent(), Some(dir));
            assert_eq!(doc, (index != 0).then(|| dir.join(expected)));
            if let Some(doc) = doc {
                assert_eq!(doc.parent(), Some(dir));
            }
            assert!(system_paths(target, Path::new("System32")).is_none());
        } else {
            assert!(system_paths(target, dir).is_none());
            assert!(if index == 3 { value.starts_with("ms-settings:") } else { value.starts_with("windowsdefender://") });
            assert!(!value.contains(['?', '#', '&', ' ', '%']));
        }
    }
    assert_eq!(ids, reference.keys().copied().collect());
    assert_eq!(counts, [12, 10, 5, 86, 2, 6]);
    assert_eq!(offline_count, 101);
}

#[test]
fn malformed_commands_never_fall_back_to_shell_or_tool() {
    for id in ["", "nonexistent", "powershell", "CALC", "calc.exe", "calc ", "calc\0", "calc\n", "../calc",
        "control?x=1", "settings_home#display", "calc%20", "cmd://calc", "services /a", "snip&calc",
        "https://example.invalid", "windowsdefender://threat", "ms-settings:display", "calc|cmd"] {
        assert!(resolve(id).is_none());
        assert_eq!(permitted(id, true), Err(SearchStatus::CommandUnavailable));
        let raw = serde_json::json!({"ok":true, "results":[{"kind":"command", "path":format!("cmd://{id}")}]});
        assert!(parse_search_pipe_response("launcher", &serde_json::to_vec(&raw).unwrap()).unwrap().is_empty());
    }
    let raw = br#"{"ok":true,"results":[
        {"path":"cmd://control","kind":"app"},
        {"path":"cmd://services","kind":"bookmark"},
        {"path":"https://example.invalid","kind":"app"},
        {"path":"ms-settings:display","kind":"file"},
        {"path":"CMD://control","kind":"command"},
        {"path":"cmd://snip","kind":"content"},
        {"path":"https://example.invalid","kind":"command"},
        {"path":"ms-settings:display","kind":"command"},
        {"path":"C:\\Fake\\calc.exe","kind":"command"},
        {"path":"control.exe","kind":"file"},
        {"path":"../calc.exe","kind":"app"}
    ]}"#;
    assert!(parse_search_pipe_response("launcher", raw).unwrap().is_empty());
    for op in ["files", "content", "status"] {
        assert!(parse_search_pipe_response(op, br#"{"ok":true,"results":[{"kind":"command","path":"cmd://control"}]}"#).unwrap().is_empty());
    }
}

#[test]
fn offline_and_bookmark_policy_is_checked_before_dispatch() {
    for id in ["mstsc", "windowsupdate", "windows_backup", "email_accounts", "activation"] {
        assert_eq!(permitted(id, true), Err(SearchStatus::OfflineBlocked));
    }
    assert_eq!(permitted("display", true), Ok(Page("ms-settings:display")));
    assert_eq!(permitted("services", true), Ok(Console("services.msc")));
    assert_eq!(bookmark_target("https://example.invalid", true), Err(SearchStatus::OfflineBlocked));
    for url in [r"https://example.invalid/\folder", "https://a/\"b", "", "cmd://control", "file:///fake", "https://", "http:///a", "ftp://test", "https://a\0b", "https://a@b"] {
        assert_eq!(bookmark_target(url, false), Err(SearchStatus::BookmarkFailed));
    }
    let example = "HTTPS://example.invalid/?a=1&b=2";
    assert_eq!(bookmark_target(example, false), Ok(example));
}

#[test]
fn failures_are_localized_and_distinct_from_ipc() {
    use super::super::i18n::format_status;
    for locale in crate::i18n::LOCALE_SPECS {
        let i18n = crate::i18n::I18nCatalog::load(locale.code);
        let mut messages = BTreeSet::new();
        for status in [SearchStatus::CommandUnavailable, SearchStatus::CommandFailed,
            SearchStatus::OfflineBlocked, SearchStatus::BookmarkFailed, SearchStatus::IpcUnavailable] {
            let (ok, msg) = format_status(&i18n, &status).unwrap();
            assert!(!ok && !msg.is_empty() && !msg.contains("cmd://"));
            assert!(messages.insert(msg), "{}", locale.code);
        }
    }
}
