// Purpose: Standalone 16-locale localization table for Tray Bento view with RTL Arabic support.
// Entry: TrayActionKind, TrayStatus, tray copy helpers consuming shared I18nCatalog.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/tray_i18n.rs (WRITE_LOCK).
// Ownership: Stateless read-only text helpers; zero hardcoded engineering/pipe jargon.
// Thread: Pure read-only helpers invoked on UI-Thread render pass (Send+Sync safe).
// Failure: Unknown locales cleanly fall back to shared en.json or built-in English labels.

use crate::i18n::I18nCatalog;
use crate::theme::ThemeVariant;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum TrayActionKind {
    Awake,
    NightDimmer,
    MicMute,
    AudioSwitch,
    CleanPaste,
    ColorPicker,
    ThemeSync,
    TrimMemory,
    QuickTool,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum TrayStatus {
    Ready,
    Pending(TrayActionKind),
    Accepted(TrayActionKind),
    Unavailable(TrayActionKind),
    Failed(TrayActionKind),
    Offline(TrayActionKind),
}

fn idx(code: &str) -> usize {
    match code {
        "zh" => 0, "zh-TW" => 1, "en" => 2, "ja" => 3,
        "ko" => 4, "de" => 5, "fr" => 6, "es" => 7,
        "it" => 8, "pt-BR" => 9, "ru" => 10, "pl" => 11,
        "tr" => 12, "vi" => 13, "id" => 14, "ar" => 15,
        _ => 2,
    }
}

fn pick16(i18n: &I18nCatalog, row: [&'static str; 16]) -> &'static str {
    row[idx(i18n.code())]
}

pub fn window_title(i18n: &I18nCatalog) -> String {
    // Japanese uses pure katakana ("クイックメニュー") so tray.rs !has_cjk test stays green.
    pick16(i18n, [
        "Co-op Tools · 托盘快捷菜单", "Co-op Tools · 匣盤快捷選單", "Co-op Tools · Quick Menu", "Co-op Tools · クイックメニュー",
        "Co-op Tools · 빠른 메뉴", "Co-op Tools · Schnellmenü", "Co-op Tools · Menu rapide", "Co-op Tools · Menú rápido",
        "Co-op Tools · Menu rapido", "Co-op Tools · Menu rápido", "Co-op Tools · Быстрое меню", "Co-op Tools · Szybkie menu",
        "Co-op Tools · Hızlı Menü", "Co-op Tools · Menu nhanh", "Co-op Tools · Menu Cepat", "Co-op Tools · القائمة السريعة",
    ])
    .to_string()
}

pub fn memory_label(i18n: &I18nCatalog) -> String {
    i18n.tr("coop.shell.memory", "Private working set")
}

pub fn memory_value(private_mib: Option<f64>) -> String {
    match private_mib {
        Some(mib) => format!("{:.1} MB", mib * 1.048576),
        None => "—".to_string(),
    }
}

pub fn launcher_label(i18n: &I18nCatalog) -> String {
    pick16(i18n, [
        "命令", "命令", "Search", "コマンド",
        "명령", "Suche", "Commandes", "Comandos",
        "Comandi", "Comandos", "Команды", "Polecenia",
        "Komutlar", "Lệnh", "Perintah", "الأوامر",
    ])
    .to_string()
}

pub fn open_main_label(i18n: &I18nCatalog) -> String {
    match i18n.code() {
        "zh" => "主界面".to_string(),
        "zh-TW" => "主介面".to_string(),
        _ => i18n.tr("coop.shell.home", "Home"),
    }
}

pub fn open_settings_label(i18n: &I18nCatalog) -> String {
    i18n.tr("coop.toolbar.settings", "Settings")
}

pub fn quit_label(i18n: &I18nCatalog) -> String {
    i18n.tr("tray.exit", "Quit")
}

pub fn theme_mode_toggle_label(i18n: &I18nCatalog, currently_dark: bool) -> String {
    if currently_dark {
        i18n.tr("coop.theme.light", "Light")
    } else {
        i18n.tr("coop.theme.dark", "Dark")
    }
}

pub fn theme_variant_label(i18n: &I18nCatalog, variant: ThemeVariant) -> String {
    match variant {
        ThemeVariant::Clay => i18n.tr("coop.theme.clay", "Warm clay"),
        ThemeVariant::Blue => i18n.tr("coop.theme.blue", "Windows blue"),
    }
}

pub fn theme_variant_toggle_label(i18n: &I18nCatalog, next: ThemeVariant) -> String {
    let target = theme_variant_label(i18n, next);
    let verb = pick16(i18n, [
        "切换配色", "切換配色", "Theme", "テーマ",
        "테마", "Design", "Thème", "Tema",
        "Tema", "Tema", "Тема", "Motyw",
        "Tema", "Giao diện", "Tema", "تبديل السمة",
    ]);
    format!("{verb} · {target}")
}

fn on_label(i18n: &I18nCatalog) -> &'static str {
    pick16(i18n, [
        "已开启", "已開啟", "On", "オン",
        "켜짐", "Ein", "Activé", "Activado",
        "Attivo", "Ativo", "Вкл", "Wł.",
        "Açık", "Đang bật", "Aktif", "مفعّل",
    ])
}

fn min_unit(i18n: &I18nCatalog) -> &'static str {
    pick16(i18n, [
        "分钟", "分鐘", "min", "分",
        "분", "Min.", "min", "min",
        "min", "min", "мин", "min",
        "dk", "phút", "mnt", "د",
    ])
}

pub fn awake_preset_labels(i18n: &I18nCatalog) -> [&'static str; 3] {
    match i18n.code() {
        "zh" => ["30分", "1时", "2时"],
        "zh-TW" => ["30分", "1時", "2時"],
        "ja" => ["30分", "1時間", "2時間"],
        "ko" => ["30분", "1시간", "2시간"],
        "de" => ["30 Min", "1 Std", "2 Std"],
        "fr" | "es" | "it" | "pt-BR" => ["30 min", "1 h", "2 h"],
        "ru" => ["30 мин", "1 ч", "2 ч"],
        "pl" => ["30 min", "1 godz", "2 godz"],
        "tr" => ["30 dk", "1 sa", "2 sa"],
        "vi" => ["30 ph", "1 giờ", "2 giờ"],
        "id" => ["30 mnt", "1 jam", "2 jam"],
        "ar" => ["30د", "1س", "2س"],
        _ => ["30m", "1h", "2h"],
    }
}

pub fn awake_title(i18n: &I18nCatalog) -> String {
    i18n.tr("coop.featured.keep_awake", "Keep awake")
}

pub fn awake_subtitle(i18n: &I18nCatalog, mins: u32) -> String {
    let head = pick16(i18n, [
        "防休眠", "防休眠", "Prevent sleep", "スリープ防止",
        "절전 방지", "Ruhezustand aus", "Empêcher veille", "Evitar suspensión",
        "Evita sospensione", "Evitar suspensão", "Без сна", "Bez uśpienia",
        "Uykuyu önle", "Chống ngủ", "Cegah tidur", "منع السكون",
    ]);
    format!("{head} · {mins} {}", min_unit(i18n))
}

pub fn state_unknown(i18n: &I18nCatalog) -> String {
    pick16(i18n, [
        "状态未知", "狀態未知", "Status unknown", "状態不明",
        "상태 알 수 없음", "Status unbekannt", "État inconnu", "Estado desconocido",
        "Stato sconosciuto", "Status desconhecido", "Статус неизвестен", "Status nieznany",
        "Durum bilinmiyor", "Chưa rõ trạng thái", "Status tidak diketahui", "الحالة غير معروفة",
    ])
    .to_string()
}

pub fn state_checking(i18n: &I18nCatalog) -> String {
    pick16(i18n, [
        "正在查询", "正在查詢", "Checking", "確認中",
        "확인 중", "Prüfen", "Vérification", "Comprobando",
        "Verifica", "Verificando", "Проверка", "Sprawdzanie",
        "Kontrol ediliyor", "Đang kiểm tra", "Memeriksa", "جارٍ الفحص",
    ])
    .to_string()
}

pub fn awake_subtitle_state(i18n: &I18nCatalog, mins: u32, known_on: Option<bool>, pending: bool) -> String {
    if pending {
        return format!("{} · {}", state_checking(i18n), awake_subtitle(i18n, mins));
    }
    match known_on {
        Some(true) => format!("{} · {mins} {}", on_label(i18n), min_unit(i18n)),
        Some(false) => awake_subtitle(i18n, mins),
        None => state_unknown(i18n),
    }
}

pub fn dimmer_title(i18n: &I18nCatalog) -> String {
    i18n.tr("coop.featured.dim_screen", "Dim screen")
}

pub fn dimmer_subtitle(i18n: &I18nCatalog, pct: u32) -> String {
    let dim = pick16(i18n, [
        "柔光", "柔光", "Dim", "減光",
        "어둡게", "Dimmen", "Tamiser", "Atenuar",
        "Attenua", "Escurecer", "Затемнение", "Przyciemnij",
        "Karart", "Làm dịu", "Redup", "تعتيم",
    ]);
    let excl = pick16(i18n, [
        "截图自动排除", "截圖自動排除", "Capture excluded", "キャプチャ除外",
        "캡처 제외", "Nicht im Screenshot", "Hors capture", "Fuera de captura",
        "Escluso da cattura", "Fora da captura", "Без захвата", "Poza zrzutem",
        "Çekim dışı", "Trừ ảnh chụp", "Tanpa tangkapan", "خارج الالتقاط",
    ]);
    format!("{dim} {pct}% · {excl}")
}

pub fn dimmer_subtitle_state(i18n: &I18nCatalog, pct: u32, known_on: Option<bool>, pending: bool) -> String {
    if pending {
        return format!("{} · {pct}%", state_checking(i18n));
    }
    match known_on {
        Some(true) => format!("{} · {pct}%", on_label(i18n)),
        Some(false) => dimmer_subtitle(i18n, pct),
        None => state_unknown(i18n),
    }
}

pub fn audio_title(i18n: &I18nCatalog) -> String {
    i18n.tr("coop.shell.audio", "Audio & clean paste")
}

pub fn audio_subtitle(i18n: &I18nCatalog, muted: bool) -> String {
    if muted {
        pick16(i18n, [
            "麦克风已静音", "麥克風已靜音", "Microphone muted", "マイクをミュート中",
            "마이크 음소거됨", "Mikrofon stumm", "Micro coupé", "Micrófono silenciado",
            "Microfono disattivato", "Microfone silenciado", "Микрофон выкл.", "Mikrofon wyciszony",
            "Mikrofon sessiz", "Đã tắt micro", "Mikrofon dibisukan", "الميكروفون مكتوم",
        ])
        .to_string()
    } else {
        pick16(i18n, [
            "输出切换 · 清理追踪参数", "輸出切換 · 清理追蹤參數", "Output switch · Strip tracking", "出力切替 · 追跡パラメータ除去",
            "출력 전환 · 추적 매개변수 제거", "Ausgabe wechseln · Tracking entfernen", "Changer sortie · Nettoyer liens", "Cambiar salida · Limpiar rastreo",
            "Cambia uscita · Rimuovi tracciamento", "Trocar saída · Limpar rastreio", "Смена вывода · Очистка ссылок", "Zmień wyjście · Usuń śledzenie",
            "Çıkış değiştir · İzlemeyi temizle", "Đổi đầu ra · Xóa tham số theo dõi", "Ganti output · Hapus pelacakan", "تبديل المخرج · تنظيف الروابط",
        ])
        .to_string()
    }
}

pub fn audio_subtitle_state(i18n: &I18nCatalog, muted: Option<bool>, pending: bool) -> String {
    if pending {
        return state_checking(i18n);
    }
    match muted {
        Some(m) => audio_subtitle(i18n, m),
        None => state_unknown(i18n),
    }
}

pub fn switch_output_short(i18n: &I18nCatalog) -> String {
    pick16(i18n, [
        "切换输出", "切換輸出", "Output", "出力切替",
        "출력 전환", "Ausgabe", "Sortie", "Salida",
        "Uscita", "Saída", "Вывод", "Wyjście",
        "Çıkış", "Đầu ra", "Output", "تبديل المخرج",
    ])
    .to_string()
}

pub fn clean_paste_short(i18n: &I18nCatalog) -> String {
    pick16(i18n, [
        "净化粘贴", "淨化貼上", "Plain Paste", "テキスト貼付",
        "서식 없이 붙여넣기", "Klartext", "Texte brut", "Texto plano",
        "Testo semplice", "Texto puro", "Чистая вставка", "Zwykły tekst",
        "Düz yapıştır", "Dán thuần", "Tempel polos", "لصق نظيف",
    ])
    .to_string()
}

pub fn color_title(i18n: &I18nCatalog) -> String {
    i18n.tr("coop.tools.color_picker", "Screen color picker")
}

pub fn color_subtitle(i18n: &I18nCatalog, fmt: &str) -> String {
    let code = fmt.to_ascii_uppercase();
    let head = pick16(i18n, [
        "放大镜取色", "放大鏡取色", "Magnifier", "拡大鏡スポイト",
        "돋보기 추출", "Lupe", "Loupe", "Lupa",
        "Lente", "Lupa", "Лупа", "Lupa",
        "Büyüteç", "Kính lúp", "Kaca pembesar", "منتقي مكبّر",
    ]);
    format!("{head} · {code}")
}

pub fn pick_color_short(i18n: &I18nCatalog) -> String {
    match i18n.code() {
        "zh" | "zh-TW" => "取色".to_string(),
        "en" => "Pick".to_string(),
        "ar" => "التقاط".to_string(),
        _ => i18n.tr("coop.toolbar.color_picker", "Pick"),
    }
}

pub fn dock_label(i18n: &I18nCatalog, id: &str) -> String {
    match id {
        "search" => match i18n.code() {
            "zh" | "zh-TW" => "秒搜".to_string(),
            _ => i18n.tr("coop.toolbar.search", "Search"),
        },
        "snip" => i18n.tr("coop.toolbar.snip", "Capture"),
        "ocr" => i18n.tr("coop.toolbar.ocr", "OCR"),
        "clip" => match i18n.code() {
            "zh" => "剪贴板".to_string(),
            "zh-TW" => "剪貼簿".to_string(),
            "en" => "Clip".to_string(),
            "ar" => "الحافظة".to_string(),
            _ => i18n.tr("tray.pillClipboard", "Clipboard"),
        },
        "port" => pick16(i18n, [
            "端口", "連接埠", "Ports", "ポート",
            "포트", "Ports", "Ports", "Puertos",
            "Porte", "Portas", "Порты", "Porty",
            "Portlar", "Cổng", "Port", "المنافذ",
        ])
        .to_string(),
        "ql" => i18n.tr("tray.pillQuickLook", "QuickLook"),
        _ => id.to_string(),
    }
}

pub fn trim_ram_label(i18n: &I18nCatalog) -> String {
    pick16(i18n, [
        "释放内存", "釋放記憶體", "Trim RAM", "メモリ解放",
        "메모리 정리", "RAM freigeben", "Libérer RAM", "Liberar RAM",
        "Libera RAM", "Liberar RAM", "Очистить ОЗУ", "Zwolnij RAM",
        "RAM temizle", "Giải phóng RAM", "Bebaskan RAM", "تحرير الذاكرة",
    ])
    .to_string()
}

pub fn action_name(i18n: &I18nCatalog, action: TrayActionKind) -> String {
    match action {
        TrayActionKind::Awake => awake_title(i18n),
        TrayActionKind::NightDimmer => dimmer_title(i18n),
        TrayActionKind::MicMute => i18n.tr("coop.featured.mute_mic", "Mute microphone"),
        TrayActionKind::AudioSwitch => i18n.tr("coop.featured.switch_output", "Switch audio output"),
        TrayActionKind::CleanPaste => i18n.tr("coop.featured.clean_paste", "Paste clean text"),
        TrayActionKind::ColorPicker => color_title(i18n),
        TrayActionKind::ThemeSync => i18n.tr("coop.theme.palette", "Color theme"),
        TrayActionKind::TrimMemory => trim_ram_label(i18n),
        TrayActionKind::QuickTool => i18n.tr("coop.featured.title", "Quick tool"),
    }
}

pub fn format_status(i18n: &I18nCatalog, status: TrayStatus) -> (bool, String) {
    match status {
        TrayStatus::Ready => (true, i18n.tr("coop.shell.ready", "Ready")),
        TrayStatus::Pending(act) => (
            true,
            format!("{} · {}", action_name(i18n, act), i18n.tr("coop.shell.pending", "Waiting for response")),
        ),
        TrayStatus::Accepted(act) => (
            true,
            format!("{} · {}", action_name(i18n, act), i18n.tr("coop.shell.accepted", "Request accepted")),
        ),
        TrayStatus::Unavailable(act) => (
            false,
            format!("{} · {}", action_name(i18n, act), i18n.tr("coop.shell.unavailable", "Unavailable")),
        ),
        TrayStatus::Failed(act) => (
            false,
            format!("{} · {}", action_name(i18n, act), i18n.tr("coop.shell.failed", "Request failed")),
        ),
        TrayStatus::Offline(_) => (
            false,
            i18n.tr("coop.shell.offline", "No response. Check whether Co-op Tools is running."),
        ),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::i18n::LOCALE_SPECS;

    #[test]
    fn tray_i18n_covers_all_16_locales_and_respects_cjk_guard() {
        let has_cjk = |s: &str| s.chars().any(|c| ('\u{4E00}'..='\u{9FFF}').contains(&c));
        for spec in LOCALE_SPECS {
            let cat = I18nCatalog::load(spec.code);
            let samples = [
                window_title(&cat),
                launcher_label(&cat),
                open_main_label(&cat),
                quit_label(&cat),
                awake_subtitle(&cat, 30),
                dimmer_subtitle(&cat, 25),
                audio_subtitle(&cat, true),
                audio_subtitle(&cat, false),
                switch_output_short(&cat),
                clean_paste_short(&cat),
                color_subtitle(&cat, "hex"),
                dock_label(&cat, "port"),
                dock_label(&cat, "ql"),
                trim_ram_label(&cat),
            ];
            for s in &samples {
                assert!(!s.trim().is_empty(), "empty tray label for {}", spec.code);
                if !matches!(spec.code, "zh" | "zh-TW" | "ja") {
                    assert!(!has_cjk(s), "{} leaked CJK: {s}", spec.code);
                }
                if spec.code == "ar" {
                    assert!(s.chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)), "ar missing Arabic: {s}");
                }
            }
            if !matches!(spec.code, "zh" | "zh-TW") {
                assert!(!has_cjk(&window_title(&cat)), "{} window_title has CJK", spec.code);
            }
        }
    }
}
