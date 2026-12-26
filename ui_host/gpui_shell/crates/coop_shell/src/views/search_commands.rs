// Purpose: Static Windows launch allowlist and trusted bilingual titles for Search.v1.
// Entry: resolve and open, called only from the search view for an explicit user action.
// Scope: L5 GPUI search. No interpretation of query, display text or pipe arguments.
// Ownership: All targets are literals. Executables and documents use the OS system directory.
// Thread: Pure lookup on search worker. User activation on UI thread.
// Failure: Unknown IDs are omitted. No fallback handler, elevation or inferred success.

use super::i18n::SearchStatus;
use Target::*;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Target {
    Program(&'static str),
    Console(&'static str),
    Panel(&'static str),
    Page(&'static str),
    Security(&'static str),
}

#[derive(Clone, Copy)]
pub(super) struct Command {
    target: Target,
    en: &'static str,
    zh: &'static str,
}

// No interpreters, DLL launchers, registry or hosts editing, or elevation-dependent accounts UI.
pub(super) fn resolve(id: &str) -> Option<Command> {
    let (target, en, zh) = match id {
        "services" => (Console("services.msc"), "Windows Services", "Windows 服务管理"),
        "devmgmt" => (Console("devmgmt.msc"), "Device Manager", "设备管理器"),
        "ncpa" => (Panel("ncpa.cpl"), "Network Connections", "网络连接与适配器"),
        "taskmgr" => (Program("taskmgr.exe"), "Task Manager", "任务管理器"),
        "resmon" => (Program("resmon.exe"), "Resource Monitor", "资源监视器"),
        "perfmon" => (Program("perfmon.exe"), "Performance Monitor", "性能监视器"),
        "diskmgmt" => (Console("diskmgmt.msc"), "Disk Management", "磁盘管理"),
        "compmgmt" => (Console("compmgmt.msc"), "Computer Management", "计算机管理"),
        "eventvwr" => (Console("eventvwr.msc"), "Event Viewer", "事件查看器"),
        "gpedit" => (Console("gpedit.msc"), "Local Group Policy Editor", "本地组策略编辑器"),
        "secpol" => (Console("secpol.msc"), "Local Security Policy", "本地安全策略"),
        "mstsc" => (Program("mstsc.exe"), "Remote Desktop Connection", "远程桌面连接"),
        "control" => (Program("control.exe"), "Control Panel", "控制面板"),
        "appwiz" => (Panel("appwiz.cpl"), "Programs and Features", "程序和功能（卸载软件）"),
        "inetcpl" => (Panel("inetcpl.cpl"), "Internet Options & Proxy", "Internet 属性与代理"),
        "firewall" => (Console("wf.msc"), "Windows Defender Firewall", "Windows 防火墙高级安全"),
        "sysdm" => (Panel("sysdm.cpl"), "System Properties", "系统属性"),
        "msinfo32" => (Program("msinfo32.exe"), "System Information", "系统信息"),
        "dxdiag" => (Program("dxdiag.exe"), "DirectX Diagnostic Tool", "DirectX 诊断工具"),
        "winver" => (Program("winver.exe"), "About Windows Version", "关于 Windows 版本"),
        "taskschd" => (Console("taskschd.msc"), "Task Scheduler", "任务计划程序"),
        "certmgr" => (Console("certmgr.msc"), "Certificate Manager", "证书管理器"),
        "cleanmgr" => (Program("cleanmgr.exe"), "Disk Cleanup", "磁盘清理"),
        "calc" => (Program("calc.exe"), "Calculator", "计算器"),
        "notepad" => (Program("notepad.exe"), "Notepad", "记事本"),
        "charmap" => (Program("charmap.exe"), "Character Map", "字符映射表"),
        "startup" => (Page("ms-settings:startupapps"), "Startup Apps Settings", "开机启动应用设置"),
        "windowsupdate" => (Page("ms-settings:windowsupdate"), "Windows Update", "Windows 更新设置"),
        "display" => (Page("ms-settings:display"), "Display & DPI Settings", "显示与缩放设置"),
        "sound" => (Panel("mmsys.cpl"), "Classic Sound Control Panel", "经典声音设备控制面板"),
        "settings_home" => (Page("ms-settings:"), "Windows Settings Home", "Windows 系统设置主页"),
        "nightlight" => (Page("ms-settings:nightlight"), "Night Light Settings", "夜间模式与护眼色温"),
        "graphics" => (Page("ms-settings:display-advancedgraphics"), "Graphics & GPU Performance Settings", "图形与显卡性能设置"),
        "sound_settings" => (Page("ms-settings:sound"), "Sound & Audio Settings", "声音与音频设备设置"),
        "volume_mixer" => (Page("ms-settings:apps-volume"), "Volume Mixer & App Volume", "音量合成器与应用音量"),
        "notifications" => (Page("ms-settings:notifications"), "Notifications & Actions Settings", "通知与操作设置"),
        "focus_assist" => (Page("ms-settings:quiethours"), "Focus Assist & Do Not Disturb", "专注助手与免打扰"),
        "power_sleep" => (Page("ms-settings:powersleep"), "Power & Sleep Settings", "电源与睡眠设置"),
        "battery" => (Page("ms-settings:batterysaver"), "Battery & Power Saver", "电池与节电模式"),
        "storage" => (Page("ms-settings:storagesense"), "Storage & Storage Sense", "存储空间与存储感知"),
        "multitasking" => (Page("ms-settings:multitasking"), "Multitasking & Snap Windows", "多任务与贴靠窗口"),
        "project_pc" => (Page("ms-settings:project"), "Projecting to This PC", "投影到此电脑"),
        "shared_experiences" => (Page("ms-settings:crossdevice"), "Shared Experiences & Nearby Sharing", "共享体验与就近共享"),
        "clipboard_settings" => (Page("ms-settings:clipboard"), "Windows Clipboard Settings", "系统剪贴板设置"),
        "remote_desktop_settings" => (Page("ms-settings:remotedesktop"), "Remote Desktop Settings", "远程桌面设置"),
        "about_pc" => (Page("ms-settings:about"), "About This PC & Device Specs", "关于本机与系统规格"),
        "recovery" => (Page("ms-settings:recovery"), "Recovery & Reset This PC", "恢复与重置此电脑"),
        "activation" => (Page("ms-settings:activation"), "Windows Activation Settings", "Windows 激活与许可证"),
        "troubleshoot" => (Page("ms-settings:troubleshoot"), "System Troubleshoot", "疑难解答与故障排查"),
        "bluetooth" => (Page("ms-settings:bluetooth"), "Bluetooth & Devices", "蓝牙与其他设备"),
        "connected_devices" => (Page("ms-settings:connecteddevices"), "Connected Devices", "已连接的设备"),
        "printers" => (Page("ms-settings:printers"), "Printers & Scanners", "打印机和扫描仪"),
        "mouse" => (Page("ms-settings:mousetouchpad"), "Mouse Settings", "鼠标设置"),
        "touchpad" => (Page("ms-settings:devices-touchpad"), "Touchpad Settings", "触摸板设置"),
        "typing" => (Page("ms-settings:typing"), "Typing & Keyboard Settings", "键入与键盘输入设置"),
        "autoplay" => (Page("ms-settings:autoplay"), "AutoPlay Settings", "自动播放设置"),
        "usb_settings" => (Page("ms-settings:usb"), "USB Settings", "USB 设备设置"),
        "phone_link" => (Page("ms-settings:mobile-devices"), "Phone Link & Mobile Devices", "手机连接与移动设备"),
        "cameras" => (Page("ms-settings:camera"), "Cameras Settings", "摄像头管理设置"),
        "pen_ink" => (Page("ms-settings:pen"), "Pen & Windows Ink", "触控笔和 Windows Ink"),
        "network_status" => (Page("ms-settings:network-status"), "Network & Internet Status", "网络和 Internet 状态"),
        "wifi" => (Page("ms-settings:network-wifi"), "Wi-Fi & Wireless Settings", "Wi-Fi 与无线网络"),
        "ethernet" => (Page("ms-settings:network-ethernet"), "Ethernet & Wired Network", "以太网与有线网络"),
        "vpn" => (Page("ms-settings:network-vpn"), "VPN Settings", "VPN 虚拟专用网络"),
        "mobile_hotspot" => (Page("ms-settings:network-mobilehotspot"), "Mobile Hotspot Settings", "移动热点设置"),
        "proxy" => (Page("ms-settings:network-proxy"), "Proxy Server Settings", "代理服务器设置"),
        "airplane_mode" => (Page("ms-settings:network-airplanemode"), "Airplane Mode", "飞行模式设置"),
        "data_usage" => (Page("ms-settings:datausage"), "Network Data Usage", "网络数据使用量"),
        "dialup" => (Page("ms-settings:network-dialup"), "Dial-up & Broadband Connections", "拨号与宽带连接"),
        "personalization" => (Page("ms-settings:personalization"), "Personalization Settings", "个性化设置"),
        "background" => (Page("ms-settings:personalization-background"), "Background & Wallpaper Settings", "背景与桌面壁纸"),
        "colors" => (Page("ms-settings:colors"), "Colors, Dark & Light Mode", "颜色与深色/浅色模式"),
        "themes" => (Page("ms-settings:themes"), "Themes, Cursors & Desktop Icons", "主题与桌面图标设置"),
        "lockscreen" => (Page("ms-settings:lockscreen"), "Lock Screen & Screen Saver", "锁屏界面与屏幕保护"),
        "fonts" => (Page("ms-settings:fonts"), "Fonts Management Settings", "字体管理设置"),
        "start_menu" => (Page("ms-settings:personalization-start"), "Start Menu Settings", "开始菜单设置"),
        "taskbar" => (Page("ms-settings:taskbar"), "Taskbar Settings", "任务栏设置"),
        "dynamic_lighting" => (Page("ms-settings:personalization-lighting"), "Dynamic Lighting (RGB)", "动态光效 (RGB 外设灯效)"),
        "installed_apps" => (Page("ms-settings:appsfeatures"), "Installed Apps & Uninstall", "已安装的应用与卸载"),
        "default_apps" => (Page("ms-settings:defaultapps"), "Default Apps & File Associations", "默认应用与打开方式"),
        "optional_features" => (Page("ms-settings:optionalfeatures"), "Optional Features", "可选功能与系统组件"),
        "offline_maps" => (Page("ms-settings:maps"), "Offline Maps Settings", "离线地图设置"),
        "video_playback" => (Page("ms-settings:videoplayback"), "Video Playback & HDR Settings", "视频播放与 HDR 设置"),
        "your_info" => (Page("ms-settings:yourinfo"), "Your Account Info", "账户与用户信息"),
        "signin_options" => (Page("ms-settings:signinoptions"), "Sign-in Options (PIN / Password / Hello)", "登录选项 (密码 / PIN / Windows Hello)"),
        "email_accounts" => (Page("ms-settings:emailandaccounts"), "Email & Accounts", "电子邮件和账户"),
        "work_school" => (Page("ms-settings:workplace"), "Access Work or School Account", "连接工作或学校账户"),
        "family_users" => (Page("ms-settings:otherusers"), "Family & Other Users", "家庭和其他用户"),
        "windows_backup" => (Page("ms-settings:backup"), "Windows Backup & Sync", "Windows 备份与同步"),
        "date_time" => (Page("ms-settings:dateandtime"), "Date & Time Settings", "日期和时间设置"),
        "region_language" => (Page("ms-settings:regionlanguage"), "Language & Region Settings", "语言和区域 / 输入法设置"),
        "region_format" => (Page("ms-settings:regionformatting"), "Region Formatting & Calendar", "区域格式与日历"),
        "speech" => (Page("ms-settings:speech"), "Speech Recognition & Voice", "语音识别与朗读设置"),
        "gamebar" => (Page("ms-settings:gaming-gamebar"), "Xbox Game Bar Settings", "Xbox Game Bar 游戏栏"),
        "gamemode" => (Page("ms-settings:gaming-gamemode"), "Game Mode Settings", "游戏模式设置"),
        "game_captures" => (Page("ms-settings:gaming-gamedvr"), "Gaming Captures & Recording", "游戏录制与捕获设置"),
        "text_size" => (Page("ms-settings:easeofaccess-display"), "Text Size & Visual Effects", "文本大小与视觉效果"),
        "magnifier" => (Page("ms-settings:easeofaccess-magnifier"), "Magnifier Settings", "放大镜设置"),
        "color_filters" => (Page("ms-settings:easeofaccess-colorfilter"), "Color Filters & Grayscale", "颜色滤镜与灰度模式"),
        "high_contrast" => (Page("ms-settings:easeofaccess-highcontrast"), "Contrast Themes (High Contrast)", "高对比度主题"),
        "captions" => (Page("ms-settings:easeofaccess-closedcaptioning"), "Closed Captions Settings", "辅助字幕设置"),
        "narrator" => (Page("ms-settings:easeofaccess-narrator"), "Narrator Screen Reader", "讲述人与屏幕朗读"),
        "windows_security" => (Page("ms-settings:windowsdefender"), "Windows Security Center", "Windows 安全中心"),
        "virus_protection" => (Security("windowsdefender://threat"), "Virus & Threat Protection", "病毒和威胁防护"),
        "firewall_settings" => (Security("windowsdefender://network"), "Firewall & Network Protection", "防火墙和网络保护"),
        "privacy_general" => (Page("ms-settings:privacy-general"), "General Privacy Settings", "常规隐私与权限设置"),
        "privacy_camera" => (Page("ms-settings:privacy-webcam"), "Camera Privacy Permissions", "相机与摄像头隐私权限"),
        "privacy_microphone" => (Page("ms-settings:privacy-microphone"), "Microphone Privacy Permissions", "麦克风隐私权限"),
        "privacy_location" => (Page("ms-settings:privacy-location"), "Location Privacy Permissions", "位置与定位隐私权限"),
        "find_my_device" => (Page("ms-settings:findmydevice"), "Find My Device", "查找我的设备"),
        "developers" => (Page("ms-settings:developers"), "For Developers Settings", "开发者选项与开发者模式"),
        "device_encryption" => (Page("ms-settings:deviceencryption"), "Device Encryption & BitLocker", "设备加密与 BitLocker"),
        "update_history" => (Page("ms-settings:windowsupdate-history"), "Windows Update History", "Windows 更新历史记录"),
        "update_options" => (Page("ms-settings:windowsupdate-options"), "Windows Update Advanced Options", "Windows 更新高级选项"),
        "delivery_optimization" => (Page("ms-settings:delivery-optimization"), "Delivery Optimization Settings", "Windows 传递优化设置"),
        _ => return None,
    };
    Some(Command { target, en, zh })
}

impl Command {
    pub(super) fn label(self, locale: &str) -> (&'static str, &'static str) {
        let labels = match locale {
            "zh" => ["Windows 工具", "Windows 管理控制台", "控制面板", "Windows 设置", "Windows 安全中心"],
            "zh-TW" => ["Windows 工具", "Windows 管理主控台", "控制台", "Windows 設定", "Windows 安全性"],
            "ja" => ["Windows ツール", "Windows 管理コンソール", "コントロール パネル", "Windows の設定", "Windows セキュリティ"],
            "ko" => ["Windows 도구", "Windows 관리 콘솔", "제어판", "Windows 설정", "Windows 보안"],
            "de" => ["Windows-Tools", "Windows-Verwaltung", "Systemsteuerung", "Windows-Einstellungen", "Windows-Sicherheit"],
            "fr" => ["Outils Windows", "Console de gestion", "Panneau de configuration", "Paramètres Windows", "Sécurité Windows"],
            "es" => ["Herramientas de Windows", "Consola de administración", "Panel de control", "Configuración de Windows", "Seguridad de Windows"],
            "it" => ["Strumenti di Windows", "Console di gestione", "Pannello di controllo", "Impostazioni di Windows", "Sicurezza di Windows"],
            "pt-BR" => ["Ferramentas do Windows", "Console de gerenciamento", "Painel de Controle", "Configurações do Windows", "Segurança do Windows"],
            "ru" => ["Средства Windows", "Консоль управления", "Панель управления", "Параметры Windows", "Безопасность Windows"],
            "pl" => ["Narzędzia systemu Windows", "Konsola zarządzania", "Panel sterowania", "Ustawienia systemu Windows", "Zabezpieczenia Windows"],
            "tr" => ["Windows Araçları", "Yönetim Konsolu", "Denetim Masası", "Windows Ayarları", "Windows Güvenliği"],
            "vi" => ["Công cụ Windows", "Bảng điều khiển quản lý", "Pa-nen Điều khiển", "Cài đặt Windows", "Bảo mật Windows"],
            "id" => ["Alat Windows", "Konsol Manajemen", "Panel Kontrol", "Pengaturan Windows", "Keamanan Windows"],
            "ar" => ["أدوات Windows", "وحدة التحكم بالإدارة", "لوحة التحكم", "إعدادات Windows", "أمان Windows"],
            _ => ["Windows Tools", "Windows Management Console", "Control Panel", "Windows Settings", "Windows Security"],
        };
        let index = match self.target {
            Program(_) => 0,
            Console(_) => 1,
            Panel(_) => 2,
            Page(_) => 3,
            Security(_) => 4,
        };
        (if locale == "zh" { self.zh } else { self.en }, labels[index])
    }
}

fn permitted(id: &str, offline: bool) -> Result<Target, SearchStatus> {
    let target = resolve(id).ok_or(SearchStatus::CommandUnavailable)?.target;
    // Guard the remote client and pages which may load online account, update or service data.
    if offline && matches!(id,
        "mstsc" | "windowsupdate" | "activation" | "troubleshoot" | "phone_link"
        | "optional_features" | "offline_maps" | "your_info" | "email_accounts" | "work_school"
        | "family_users" | "windows_backup" | "find_my_device" | "delivery_optimization"
    ) {
        return Err(SearchStatus::OfflineBlocked);
    }
    Ok(target)
}

#[cfg(any(windows, test))]
fn system_paths(target: Target, dir: &std::path::Path) -> Option<(std::path::PathBuf, Option<std::path::PathBuf>)> {
    if !dir.is_absolute() {
        return None;
    }
    match target {
        Program(exe) => Some((dir.join(exe), None)),
        Console(msc) => Some((dir.join("mmc.exe"), Some(dir.join(msc)))),
        Panel(cpl) => Some((dir.join("control.exe"), Some(dir.join(cpl)))),
        Page(_) | Security(_) => None,
    }
}

#[cfg(windows)]
fn system_directory() -> Option<std::path::PathBuf> {
    use std::os::windows::ffi::OsStringExt;
    #[link(name = "kernel32")]
    extern "system" {
        fn GetSystemDirectoryW(buffer: *mut u16, size: u32) -> u32;
    }
    let mut buf = [0u16; 32768];
    let n = unsafe { GetSystemDirectoryW(buf.as_mut_ptr(), buf.len() as u32) } as usize;
    (n > 0 && n < buf.len()).then(|| std::ffi::OsString::from_wide(&buf[..n]).into())
}

pub(super) fn open(id: &str, offline: bool) -> Result<(), SearchStatus> {
    let target = permitted(id, offline)?;
    if let Page(uri) | Security(uri) = target {
        return shell_open(uri).map_err(|_| SearchStatus::CommandFailed);
    }
    #[cfg(windows)]
    {
        use std::process::{Command, Stdio};
        let dir = system_directory().ok_or(SearchStatus::CommandUnavailable)?;
        let (exe, document) = system_paths(target, &dir).ok_or(SearchStatus::CommandUnavailable)?;
        if !exe.is_file() || document.as_ref().is_some_and(|path| !path.is_file()) {
            return Err(SearchStatus::CommandUnavailable);
        }
        // CreateProcess through std, with an absolute application path. No shell verb or UAC retry.
        Command::new(exe)
            .args(document)
            .current_dir(dir)
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .spawn()
            .map(|_| ())
            .map_err(|_| SearchStatus::CommandFailed)
    }
    #[cfg(not(windows))]
    Err(SearchStatus::CommandUnavailable)
}

fn bookmark_target(url: &str, offline: bool) -> Result<&str, SearchStatus> {
    if offline {
        return Err(SearchStatus::OfflineBlocked);
    }
    let (scheme, rest) = url.split_once("://").ok_or(SearchStatus::BookmarkFailed)?;
    let host = rest.split(['/', '?', '#']).next().unwrap_or_default();
    if !(scheme.eq_ignore_ascii_case("https") || scheme.eq_ignore_ascii_case("http"))
        || host.is_empty() || host.contains('@') || url.contains(['\\', '"'])
        || url.chars().any(|c| c.is_control() || c.is_whitespace())
    {
        return Err(SearchStatus::BookmarkFailed);
    }
    Ok(url)
}

pub(super) fn open_bookmark(url: &str, offline: bool) -> Result<(), SearchStatus> {
    shell_open(bookmark_target(url, offline)?).map_err(|_| SearchStatus::BookmarkFailed)
}

fn shell_open(target: &str) -> Result<(), String> {
    crate::win32_shell_ops::shell_execute_open_no_ui(target)
}

#[cfg(test)]
#[path = "search_command_tests.rs"]
mod tests;
