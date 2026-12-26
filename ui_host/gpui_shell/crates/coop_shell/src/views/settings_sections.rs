// Purpose: Runtime preferences, integration and hotkey rows.
// Entry: render_settings_integration_card and render_settings_hotkeys_card.
// Scope: Settings page sections and localized privacy help.
// Ownership: CoopShellView owns page state and application commands.
// Thread: GPUI UI thread only.
// Failure: The shell reports rejected configuration changes or failed host requests.
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    div, px, Context, Div, InteractiveElement, IntoElement, MouseButton, ParentElement,
    SharedString, StatefulInteractiveElement as _, Styled as _,
};

use crate::catalog::find_tool_by_key;
use crate::primitives::{
    coop_button, coop_clipped_list_container, coop_inset_divider_rtl, coop_keycap_row,
    coop_list_icon, coop_list_row_rtl, coop_segmented_control, coop_switch, ButtonKind,
};
use crate::settings_store::SettingsStore;
use crate::shell_view::CoopShellView;
use crate::theme::{CoopThemeTokens, IconTileTone};
use crate::typography::{cached_mono_font, tabular_num_features, CoopTypographyExt};

fn offline_idx(code: &str) -> usize {
    match code {
        "zh" => 0,
        "zh-TW" => 1,
        "en" => 2,
        "ja" => 3,
        "ko" => 4,
        "de" => 5,
        "fr" => 6,
        "es" => 7,
        "it" => 8,
        "pt-BR" => 9,
        "ru" => 10,
        "pl" => 11,
        "tr" => 12,
        "vi" => 13,
        "id" => 14,
        "ar" => 15,
        _ => 2,
    }
}

fn offline_pick(code: &str, row: [&'static str; 16]) -> &'static str {
    row[offline_idx(code)]
}

#[derive(Clone, Copy)]
enum OfflineText {
    Title,
    OnHint,
    OffHint,
    EnvLocked,
    ConfigLocked,
    BadgeOn,
    BadgeOff,
}

fn offline_text(code: &str, key: OfflineText) -> &'static str {
    match key {
        OfflineText::Title => offline_pick(code, [
            "纯离线模式", "純離線模式", "Pure Offline Mode", "完全オフラインモード",
            "완전 오프라인 모드", "Reiner Offline-Modus", "Mode hors ligne strict", "Modo sin conexión estricto",
            "Modalità offline pura", "Modo offline estrito", "Полностью автономный режим", "Tryb całkowicie offline",
            "Tam Çevrimdışı Mod", "Chế độ ngoại tuyến hoàn toàn", "Mode Luring Murni", "وضع عدم الاتصال الكامل",
        ]),
        OfflineText::OnHint => offline_pick(code, [
            "已阻断所有出站翻译与 WebDAV / S3 手动同步，保留本地词表与目录备份。",
            "已阻斷所有出站翻譯與 WebDAV / S3 手動同步，保留本地詞表與目錄備份。",
            "Blocks all outbound translation and manual WebDAV / S3 sync; local glossary and folder backup stay available.",
            "外部翻訳と手動 WebDAV / S3 同期をすべて遮断し、ローカル用語集とフォルダバックアップを維持します。",
            "모든 외부 번역 및 수동 WebDAV / S3 동기화를 차단하고 로컬 용어집과 폴더 백업을 유지합니다。",
            "Blockiert alle ausgehenden Übersetzungen und manuelle WebDAV/S3-Synchronisierung; lokales Glossar und Ordnersicherung bleiben verfügbar.",
            "Bloque toute traduction sortante et toute synchro WebDAV / S3 manuelle ; le glossaire local et la sauvegarde sur dossier restent actifs.",
            "Bloquea toda traducción saliente y sincronización manual WebDAV / S3; el glosario local y la copia en carpeta siguen disponibles.",
            "Blocca tutte le traduzioni esterne e la sincronizzazione manuale WebDAV / S3; glossario locale e backup su cartella restano attivi.",
            "Bloqueia toda tradução externa e sincronização manual WebDAV / S3; glossário local e backup em pasta permanecem ativos.",
            "Блокирует все внешние переводы и ручную синхронизацию WebDAV / S3; локальный глоссарий и резервные копии в папку работают.",
            "Blokuje wszystkie wychodzące tłumaczenia i ręczną synchronizację WebDAV / S3; lokalny słownik i kopia do folderu nadal działają.",
            "Tüm giden çevirileri ve manuel WebDAV / S3 eşitlemesini engeller; yerel sözlük ve klasör yedekleme çalışmaya devam eder.",
            "Chặn mọi dịch thuật ra ngoài và đồng bộ WebDAV / S3 thủ công; từ điển cục bộ và sao lưu thư mục vẫn hoạt động.",
            "Memblokir semua terjemahan keluar dan sinkronisasi manual WebDAV / S3; glosarium lokal dan cadangan folder tetap aktif.",
            "يحظر جميع الترجمات الصادرة والمزامنة اليدوية عبر WebDAV / S3 مع إبقاء المعجم المحلي والنسخ الاحتياطي للمجلدات متاحين.",
        ]),
        OfflineText::OffHint => offline_pick(code, [
            "关闭时，出站翻译与手动云同步仍需每次由用户主动确认。",
            "關閉時，出站翻譯與手動雲同步仍需每次由使用者主動確認。",
            "When off, outbound translation and manual cloud sync still require explicit consent each time.",
            "オフの場合でも、外部翻訳と手動クラウド同期には毎回明示的な同意が必要です。",
            "꺼져 있어도 외부 번역과 수동 클라우드 동기화는 매번 명시적 동의가 필요합니다。",
            "Auch wenn deaktiviert, erfordern ausgehende Übersetzungen und manuelle Cloud-Synchronisierung jedes Mal ausdrückliche Zustimmung.",
            "Lorsque désactivé, toute traduction sortante et synchro cloud manuelle exige toujours un consentement explicite.",
            "Aunque esté desactivado, la traducción saliente y la sincronización manual siguen requiriendo consentimiento explícito.",
            "Anche se disattivato, la traduzione esterna e la sincronizzazione manuale richiedono comunque il consenso esplicito.",
            "Mesmo desativado, a tradução externa e a sincronização manual ainda exigem consentimento explícito a cada uso.",
            "Даже при выключении внешние переводы и ручная синхронизация требуют явного согласия каждый раз.",
            "Po wyłączeniu tłumaczenia online i ręczna synchronizacja nadal wymagają każdorazowej wyraźnej zgody.",
            "Kapalıyken bile giden çeviri ve manuel bulut eşitleme her seferinde açık onay gerektirir.",
            "Ngay cả khi tắt, dịch thuật ra ngoài và đồng bộ thủ công vẫn cần sự đồng ý rõ ràng mỗi lần.",
            "Saat nonaktif, terjemahan keluar dan sinkronisasi manual tetap memerlukan persetujuan eksplisit setiap kali.",
            "عند الإيقاف، لا تزال الترجمة الصادرة والمزامنة اليدوية تتطلبان موافقة صريحة في كل مرة.",
        ]),
        OfflineText::EnvLocked => offline_pick(code, [
            "已由环境变量强制锁定为纯离线。", "已由環境變數強制鎖定為純離線。",
            "Forced offline by environment variable.", "環境変数により完全オフラインに固定されています。",
            "환경 변수에 의해 완전 오프라인으로 잠겨 있습니다.", "Durch Umgebungsvariable auf Offline gesperrt.",
            "Verrouillé hors ligne par une variable d'environnement.", "Bloqueado sin conexión por variable de entorno.",
            "Bloccato offline dalla variabile d'ambiente.", "Bloqueado offline por variável de ambiente.",
            "Заблокировано в автономном режиме переменной среды.", "Zablokowane offline przez zmienną środowiskową.",
            "Ortam değişkeni tarafından çevrimdışı kilitlendi.", "Đã bị khóa ngoại tuyến bởi biến môi trường.",
            "Dikunci luring oleh variabel lingkungan.", "مغلق في وضع عدم الاتصال بواسطة متغير بيئة.",
        ]),
        OfflineText::ConfigLocked => offline_pick(code, [
            "已由本地配置文件锁定为纯离线。", "已由本地設定檔鎖定為純離線。",
            "Also locked offline by local configuration.", "ローカル設定ファイルでもオフラインに固定されています。",
            "로컬 구성 파일에 의해서도 오프라인으로 잠겨 있습니다.", "Zusätzlich durch lokale Konfigurationsdatei gesperrt.",
            "Également verrouillé hors ligne par la configuration locale.", "También bloqueado sin conexión por la configuración local.",
            "Bloccato offline anche dalla configurazione locale.", "Também bloqueado offline pela configuração local.",
            "Также заблокировано локальным файлом конфигурации.", "Również zablokowane przez lokalny plik konfiguracji.",
            "Yerel yapılandırma dosyası tarafından da kilitlendi.", "Cũng bị khóa ngoại tuyến bởi tệp cấu hình cục bộ.",
            "Juga dikunci luring oleh konfigurasi lokal.", "مغلق أيضًا في وضع عدم الاتصال عبر ملف الإعدادات المحلي.",
        ]),
        OfflineText::BadgeOn => offline_pick(code, [
            "已锁定", "已鎖定", "Locked", "ロック中", "잠김", "Gesperrt", "Verrouillé", "Bloqueado",
            "Bloccato", "Bloqueado", "Заблокировано", "Zablokowano", "Kilitli", "Đã khóa", "Terkunci", "مغلق",
        ]),
        OfflineText::BadgeOff => offline_pick(code, [
            "按需确认", "按需確認", "Ask first", "毎回確認", "매번 확인", "Erst fragen", "Demander", "Preguntar",
            "Chiedi", "Perguntar", "Спрашивать", "Pytaj", "Önce sor", "Hỏi trước", "Tanya dulu", "اطلب الإذن",
        ]),
    }
}

#[derive(Clone, Copy)]
enum MemoryModeText {
    Title,
    WarmHint,
    DestroyHint,
    BadgeWarm,
    BadgeDestroy,
}

fn memory_mode_text(code: &str, key: MemoryModeText) -> &'static str {
    match key {
        MemoryModeText::Title => offline_pick(
            code,
            [
                "极致低内存销毁模式",
                "極致低記憶體銷毀模式",
                "Ultra-Low Memory Destroy Mode",
                "極低メモリ破棄モード",
                "초저메모리 종료 모드",
                "Speichersparender Beenden-Modus",
                "Mode destruction mémoire ultra-faible",
                "Modo de memoria ultrabaja",
                "Modalità memoria ultra-bassa",
                "Modo de memória ultrabaixa",
                "Режим сверхнизкой памяти",
                "Tryb ultraniskiej pamięci",
                "Ultra Düşük Bellek Modu",
                "Chế độ giải phóng bộ nhớ tối đa",
                "Mode Memori Sangat Rendah",
                "وضع الذاكرة المنخفضة جداً",
            ],
        ),
        MemoryModeText::WarmHint => offline_pick(
            code,
            [
                "默认隐藏复用后台预热窗口，再次唤起接近瞬开。",
                "預設隱藏重用背景預熱視窗，再次喚起接近瞬開。",
                "Keeps prewarmed views hidden for near-instant reopen.",
                "プリウォーム済みウィンドウを非表示で再利用し、即座に再表示します。",
                "예열된 창을 숨겨 재사용하여 즉시 다시 엽니다.",
                "Hält vorgewärmte Fenster verborgen für schnelles Öffnen.",
                "Garde les vues préchauffées masquées pour une réouverture rapide.",
                "Mantiene las vistas ocultas para reabrir al instante.",
                "Mantiene le viste nascoste per riaprirle rapidamente.",
                "Mantém janelas ocultas para reabrir rápido.",
                "Держит окна скрытыми для мгновенного повторного открытия.",
                "Utrzymuje ukryte okna do szybkiego ponownego otwarcia.",
                "Hızlı açılış için ön ısıtmalı pencereleri gizli tutar.",
                "Giữ cửa sổ ẩn để mở lại tức thì.",
                "Menyimpan jendela tersembunyi agar cepat dibuka kembali.",
                "يُبقي النوافذ مخفية لإعادة الفتح الفوري.",
            ],
        ),
        MemoryModeText::DestroyHint => offline_pick(
            code,
            [
                "关闭窗口时彻底销毁 UI 视图并写入 destroy_ui.flag，优先压缩常驻内存。",
                "關閉視窗時徹底銷毀 UI 視圖並寫入 destroy_ui.flag，優先壓縮常駐記憶體。",
                "Destroys UI views on close to minimize resident memory (writes destroy_ui.flag).",
                "終了時に UI ビューを破棄し、常駐メモリを最小化します（destroy_ui.flag）。",
                "닫을 때 UI 뷰를 제거해 상주 메모리를 최소화합니다(destroy_ui.flag).",
                "Zerstört UI-Ansichten beim Schließen für minimalen Speicher (destroy_ui.flag).",
                "Détruit les vues UI à la fermeture pour réduire la mémoire (destroy_ui.flag).",
                "Destruye las vistas al cerrar para minimizar la memoria (destroy_ui.flag).",
                "Distrugge le viste alla chiusura per ridurre la memoria (destroy_ui.flag).",
                "Destrói as vistas ao fechar para minimizar a memória (destroy_ui.flag).",
                "Уничтожает UI при закрытии для минимума памяти (destroy_ui.flag).",
                "Niszczy widoki UI przy zamknięciu dla minimum pamięci (destroy_ui.flag).",
                "Kapatırken UI görünümlerini yok eder ve belleği küçültür (destroy_ui.flag).",
                "Hủy giao diện khi đóng để tối ưu bộ nhớ (destroy_ui.flag).",
                "Hancurkan tampilan UI saat ditutup untuk hemat memori (destroy_ui.flag).",
                "يتلف واجهة المستخدم عند الإغلاق لتقليل الذاكرة (destroy_ui.flag).",
            ],
        ),
        MemoryModeText::BadgeWarm => offline_pick(
            code,
            [
                "隐藏复用",
                "隱藏重用",
                "Warm reuse",
                "非表示再利用",
                "숨김 재사용",
                "Warm-Reuse",
                "Réutilisation",
                "Reuso rápido",
                "Riutilizzo",
                "Reuso rápido",
                "Быстрый повтор",
                "Szybkie wznowienie",
                "Hızlı yeniden",
                "Tái sử dụng",
                "Pakai ulang",
                "إعادة استخدام",
            ],
        ),
        MemoryModeText::BadgeDestroy => offline_pick(
            code,
            [
                "按需销毁",
                "按需銷毀",
                "Destroy on close",
                "終了時破棄",
                "종료 시 제거",
                "Beim Schließen",
                "Détruire",
                "Destruir",
                "Distruggi",
                "Destruir",
                "Уничтожать",
                "Niszcz",
                "Yok et",
                "Hủy khi đóng",
                "Hancurkan",
                "إتلاف عند الإغلاق",
            ],
        ),
    }
}

#[derive(Clone, Copy)]
enum SettingsHint {
    PortConfirm,
    StripUtm,
    DefaultColorFormat,
    DesktopShortcut,
    StartMenuShortcut,
    CleanNow,
    HotkeyInactive,
    HotkeyActive,
    HotkeyClear,
}

fn settings_hint(code: &str, key: SettingsHint) -> &'static str {
    match key {
        SettingsHint::PortConfirm => offline_pick(code, [
            "结束端口进程前二次确认", "結束連接埠程序前確認", "Confirm before killing port process", "ポートプロセスの終了前に確認",
            "포트 프로세스 종료 전 확인", "Vor Beenden von Port-Prozessen bestätigen", "Confirmer avant de terminer un processus port", "Confirmar antes de finalizar proceso de puerto",
            "Conferma prima di terminare il processo porta", "Confirmar antes de encerrar processo de porta", "Подтверждать завершение процесса порта", "Potwierdź przed zakończeniem procesu portu",
            "Port işlemini sonlandırmadan önce onayla", "Xác nhận trước khi kết thúc tiến trình cổng", "Konfirmasi sebelum menghentikan proses port", "تأكيد قبل إنهاء العملية",
        ]),
        SettingsHint::StripUtm => offline_pick(code, [
            "净化粘贴时去除追踪参数 (UTM)", "淨化貼上自動移除追蹤參數 (UTM)", "Strip tracking parameters (UTM) on clean paste", "クリーンペースト時に追跡パラメータ (UTM) を除去",
            "클린 붙여넣기 시 추적 매개변수(UTM) 제거", "Tracking-Parameter (UTM) beim Klartext-Einfügen entfernen", "Supprimer les paramètres de suivi (UTM) au collage brut", "Quitar parámetros de rastreo (UTM) al pegar limpio",
            "Rimuovi parametri di tracciamento (UTM) nell'incolla semplice", "Remover parâmetros de rastreio (UTM) ao colar limpo", "Удалять UTM-метки при чистой вставке", "Usuwaj parametry śledzące (UTM) przy czystym wklejaniu",
            "Düz yapıştırmada izleme parametrelerini (UTM) temizle", "Xóa tham số theo dõi (UTM) khi dán thuần", "Hapus parameter pelacakan (UTM) saat tempel polos", "إزالة معلمات التتبع عند اللصق",
        ]),
        SettingsHint::DefaultColorFormat => offline_pick(code, [
            "取色默认格式", "取色預設格式", "Default color format", "カラー取得の既定形式",
            "기본 색상 형식", "Standard-Farbformat", "Format de couleur par défaut", "Formato de color predeterminado",
            "Formato colore predefinito", "Formato de cor padrão", "Формат цвета по умолчанию", "Domyślny format koloru",
            "Varsayılan renk biçimi", "Định dạng màu mặc định", "Format warna bawaan", "تنسيق اللون الافتراضي",
        ]),
        SettingsHint::DesktopShortcut => offline_pick(code, [
            "桌面快捷方式", "桌面捷徑", "Desktop", "デスクトップ",
            "바탕 화면", "Desktop", "Bureau", "Escritorio",
            "Desktop", "Área de trabalho", "Рабочий стол", "Pulpit",
            "Masaüstü", "Màn hình nền", "Desktop", "اختصار سطح المكتب",
        ]),
        SettingsHint::StartMenuShortcut => offline_pick(code, [
            "开始菜单", "開始功能表", "Start Menu", "スタートメニュー",
            "시작 메뉴", "Startmenü", "Menu Démarrer", "Menú Inicio",
            "Menu Start", "Menu Iniciar", "Меню Пуск", "Menu Start",
            "Başlat Menüsü", "Menu Bắt đầu", "Menu Mulai", "قائمة ابدأ",
        ]),
        SettingsHint::CleanNow => offline_pick(code, [
            "立即清理", "立即清理", "Clean Now", "今すぐ整理",
            "지금 정리", "Jetzt bereinigen", "Nettoyer", "Limpiar ahora",
            "Pulisci ora", "Limpar agora", "Очистить", "Wyczyść teraz",
            "Şimdi temizle", "Dọn ngay", "Bersihkan", "تنظيف الآن",
        ]),
        SettingsHint::HotkeyInactive => offline_pick(code, [
            "未生效", "未生效", "Not active", "無効",
            "비활성", "Inaktiv", "Inactif", "Inactivo",
            "Non attivo", "Inativo", "Неактивно", "Nieaktywny",
            "Etkin değil", "Chưa kích hoạt", "Tidak aktif", "غير مفعّل",
        ]),
        SettingsHint::HotkeyActive => offline_pick(code, [
            "当前生效", "目前生效", "Active now", "現在有効",
            "현재 활성", "Aktiv", "Actif", "Activo",
            "Attivo ora", "Ativo agora", "Активно", "Aktywny",
            "Şimdi etkin", "Đang hiệu lực", "Aktif", "المفعّل حاليًا",
        ]),
        SettingsHint::HotkeyClear => offline_pick(code, [
            "解绑", "解綁", "Clear", "解除",
            "해제", "Lösen", "Effacer", "Quitar",
            "Rimuovi", "Limpar", "Сбросить", "Wyczyść",
            "Temizle", "Gỡ phím", "Hapus", "إزالة",
        ]),
    }
}

impl CoopShellView {
    pub(crate) fn render_settings_memory_mode_card(
        &self,
        t: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let active = self.settings.destroy_ui;
        let code = self.i18n.code();
        let badge = memory_mode_text(
            code,
            if active {
                MemoryModeText::BadgeDestroy
            } else {
                MemoryModeText::BadgeWarm
            },
        );
        let hint = memory_mode_text(
            code,
            if active {
                MemoryModeText::DestroyHint
            } else {
                MemoryModeText::WarmHint
            },
        );
        let control = self
            .settings_row()
            .child(
                div()
                    .text_caption_regular()
                    .text_color(t.text_2)
                    .child(badge),
            )
            .child(
                coop_switch("settings-destroy-ui-switch", active, false, t).on_click(cx.listener(
                    |this, _, _, cx| {
                        this.persist_edit(cx, |s| s.destroy_ui = !s.destroy_ui);
                    },
                )),
            );
        coop_list_row_rtl(
            "memory-mode",
            "nav-window",
            IconTileTone::Blue,
            memory_mode_text(code, MemoryModeText::Title),
            hint,
            control.into_any_element(),
            t,
            self.i18n.is_rtl(),
        )
    }

    fn settings_row(&self) -> Div {
        div()
            .flex()
            .when(self.i18n.is_rtl(), |d| d.flex_row_reverse())
            .items_center()
            .flex_wrap()
            .gap(px(10.))
    }

    pub(crate) fn keycast_controls(&self, t: &CoopThemeTokens, cx: &mut Context<Self>) -> impl IntoElement {
        let rtl = self.i18n.is_rtl();
        let text = |key| self.i18n.text(key);
        let active_pos = crate::settings_store::normalize_keycast_position(&self.settings.keycast_position);
        let active_mode = crate::settings_store::normalize_keycast_filter_mode(&self.settings.keycast_filter_mode);
        let (hover_bg, press_bg, focus_col) = (t.hover, t.press, t.accent);
        let pos_rows: [[(&'static str, &'static str, u8, bool); 3]; 2] = [
            [
                ("top_left", "keycast.posTopLeft", 0, true),
                ("top_center", "keycast.posTopCenter", 1, true),
                ("top_right", "keycast.posTopRight", 2, true),
            ],
            [
                ("bottom_left", "keycast.posBottomLeft", 0, false),
                ("bottom_center", "keycast.posBottomCenter", 1, false),
                ("bottom_right", "keycast.posBottomRight", 2, false),
            ],
        ];
        // Physical screen left/center/right never reverses in RTL locales.
        let mut screen_grid = div()
            .flex().flex_col().gap(px(6.)).w_full().max_w(px(396.)).p(px(8.))
            .rounded(px(t.radius_card)).bg(t.tile).border_1().border_color(t.line);
        for row_items in pos_rows {
            let mut line = div().flex().flex_row().gap(px(6.)).w_full();
            for (pos_id, key, align, is_top) in row_items {
                let selected = active_pos == pos_id;
                let anchor_bar = div()
                    .flex().flex_row().w_full()
                    .when(align == 0, |d| d.justify_start())
                    .when(align == 1, |d| d.justify_center())
                    .when(align == 2, |d| d.justify_end())
                    .child(
                        div().w(px(18.)).h(px(4.)).rounded(px(2.))
                            .bg(if selected { t.accent } else { t.text_3 }),
                    );
                let caption = div()
                    .w_full().truncate().text_center().text_caption_regular()
                    .text_color(if selected { t.text } else { t.text_2 })
                    .child(text(key));
                let cell = div()
                    .id(SharedString::from(format!("keycast-pos-{pos_id}")))
                    .tab_index(0).cursor_pointer().flex().flex_col().justify_between()
                    .flex_1().min_w_0().h(px(48.)).px(px(6.)).py(px(6.))
                    .rounded(px(t.radius_control)).border_1()
                    .border_color(if selected { t.accent } else { t.line })
                    .when(selected, |d| d.bg(t.surface))
                    .hover(move |d| if selected { d } else { d.bg(hover_bg) })
                    .active(move |d| d.bg(press_bg))
                    .focus_visible(move |d| d.border_color(focus_col))
                    .on_click(cx.listener(move |this, _, _, cx| {
                        this.persist_edit(cx, |s| s.keycast_position = pos_id.to_string());
                    }));
                let pos_grid_cell = if is_top {
                    cell.child(anchor_bar).child(caption)
                } else {
                    cell.child(caption).child(anchor_bar)
                };
                line = line.child(pos_grid_cell);
            }
            screen_grid = screen_grid.child(line);
        }
        let tiers: [(&'static str, &'static str, &'static str, &[&'static str]); 4] = [
            ("shortcuts_and_confirm", "keycast.filterSmartShortcuts", "keycast.filterSmartShortcutsDesc", &["Ctrl+C", "Enter"]),
            ("shortcuts_only", "keycast.onlyShortcuts", "keycast.onlyShortcutsDesc", &["Ctrl+C", "Esc"]),
            ("with_single_modifiers", "keycast.filterWithModifiers", "keycast.filterWithModifiersDesc", &["Alt", "Win"]),
            ("all_keys", "keycast.filterAllKeys", "keycast.filterAllKeysDesc", &["A", "Ctrl+C"]),
        ];
        let mut tier_grid = div()
            .flex().flex_wrap().gap(px(8.)).w_full()
            .when(rtl, |d| d.flex_row_reverse());
        for (mode_id, title_key, desc_key, samples) in tiers {
            let selected = active_mode == mode_id;
            let radio_dot = div()
                .flex().items_center().justify_center().flex_shrink_0()
                .size(px(14.)).rounded_full().border_1()
                .border_color(if selected { t.accent } else { t.text_3 })
                .when(selected, |d| d.child(div().size(px(6.)).rounded_full().bg(t.accent)));
            let tier_card = div()
                .id(SharedString::from(format!("keycast-tier-{mode_id}")))
                .tab_index(0).cursor_pointer().flex().flex_col().gap(px(6.))
                .flex_1().min_w(px(230.)).p(px(10.))
                .rounded(px(t.radius_control)).border_1()
                .border_color(if selected { t.accent } else { t.line })
                .bg(if selected { t.surface } else { t.tile })
                .hover(move |d| if selected { d } else { d.bg(hover_bg) })
                .active(move |d| d.bg(press_bg))
                .focus_visible(move |d| d.border_color(focus_col))
                .on_click(cx.listener(move |this, _, _, cx| {
                    this.persist_edit(cx, |s| s.keycast_filter_mode = mode_id.to_string());
                }))
                .child(
                    div().flex().items_center().justify_between().gap(px(8.))
                        .when(rtl, |d| d.flex_row_reverse())
                        .child(
                            div().flex().items_center().gap(px(8.)).min_w_0().flex_1()
                                .when(rtl, |d| d.flex_row_reverse())
                                .child(radio_dot)
                                .child(
                                    div().min_w_0().flex_1().text_ui_regular().text_color(t.text)
                                        .when(rtl, |d| d.text_right())
                                        .child(text(title_key)),
                                ),
                        )
                        .child(coop_keycap_row(samples, t, false)),
                )
                .child(
                    div().text_caption_regular().text_color(t.text_2)
                        .when(rtl, |d| d.text_right())
                        .child(text(desc_key)),
                );
            tier_grid = tier_grid.child(tier_card);
        }
        let durations = [1000, 2500, 5000];
        let duration_row = self.settings_row().justify_between().flex_wrap().gap(px(8.))
            .child(div().text_ui_regular().child(text("keycast.displayDuration")))
            .child(coop_segmented_control(
                "keycast-duration", &["1 s", "2.5 s", "5 s"],
                durations.iter().position(|v| *v == self.settings.keycast_duration).unwrap_or(usize::MAX), t,
                cx.listener(move |this, i: &usize, _, cx| {
                    this.persist_edit(cx, |s| s.keycast_duration = durations[*i]);
                }),
            ));
        div().flex().flex_col().gap(px(14.)).p(px(18.))
            .child(div().flex().flex_col().gap(px(8.)).when(rtl, |d| d.items_end())
                .child(div().text_ui_regular().text_color(t.text).child(text("keycast.positionSection")))
                .child(screen_grid))
            .child(div().flex().flex_col().gap(px(8.))
                .child(div().text_ui_regular().text_color(t.text).when(rtl, |d| d.text_right()).child(text("keycast.filterSection")))
                .child(tier_grid))
            .child(duration_row)
    }

    fn shortcut_name(&self, key: &str) -> String {
        if key == "audio_clean_paste.audio" {
            return self.i18n.text("coop.featured.switch_output");
        }
        if key == crate::hotkeys::REVERSE {
            return self.i18n.text("coop.shell.reverse");
        }
        find_tool_by_key(key)
            .map(|tool| self.i18n.tr(tool.i18n_name_key, tool.name_en))
            .unwrap_or_else(|| self.i18n.text("common.unknown"))
    }

    pub(crate) fn render_settings_pure_offline_card(
        &self,
        t: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let code = self.i18n.code();
        let env_locked = SettingsStore::env_pure_offline();
        let cfg_locked = self.store.is_legacy_config_offline();
        let locked = self.settings.pure_offline
            || env_locked
            || cfg_locked
            || self.store.is_pure_offline_flag_set();
        let hint = offline_text(
            code,
            if env_locked {
                OfflineText::EnvLocked
            } else if cfg_locked && !self.settings.pure_offline {
                OfflineText::ConfigLocked
            } else if locked {
                OfflineText::OnHint
            } else {
                OfflineText::OffHint
            },
        );
        let badge = offline_text(
            code,
            if locked {
                OfflineText::BadgeOn
            } else {
                OfflineText::BadgeOff
            },
        );
        let switch = coop_switch("settings-pure-offline-switch", locked, env_locked, t).when(
            !env_locked,
            |d| {
                d.on_click(cx.listener(move |this, _, _, cx| {
                    this.persist_edit(cx, |s| s.pure_offline = !locked);
                }))
            },
        );
        let trailing = self
            .settings_row()
            .child(
                div()
                    .text_caption_regular()
                    .text_color(t.text_2)
                    .child(badge),
            )
            .child(switch);
        coop_list_row_rtl(
            "offline-mode",
            "tool-locksmith",
            IconTileTone::Amber,
            offline_text(code, OfflineText::Title),
            hint,
            trailing.into_any_element(),
            t,
            self.i18n.is_rtl(),
        )
    }

    pub(super) fn format_segments(
        &self,
        id: &'static str,
        t: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let formats = ["HEX", "RGB", "OKLCH", "HSL"];
        let index = formats
            .iter()
            .position(|f| f.eq_ignore_ascii_case(&self.settings.color_picker_format))
            .unwrap_or(0);
        coop_segmented_control(
            id,
            &formats,
            index,
            t,
            cx.listener(move |this, next: &usize, _, cx| {
                if *next != index {
                    this.set_color_picker_format(formats[*next], cx);
                }
            }),
        )
    }

    pub(crate) fn render_settings_runtime_prefs_card(
        &self,
        t: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let code = self.i18n.code();
        let port = settings_hint(code, SettingsHint::PortConfirm);
        let utm = settings_hint(code, SettingsHint::StripUtm);
        let fmt = settings_hint(code, SettingsHint::DefaultColorFormat);
        let duration = self.i18n.tr_fmt(
            "searchPage.minutesOption",
            "{{count}} min",
            &[("count", &self.settings.awake_minutes.to_string())],
        );
        let adjust = |id: &'static str, label: &'static str, delta| {
            coop_button(id, label, None, ButtonKind::Ghost, t)
                .min_w(px(44.))
                .px(px(6.))
                .h(px(30.))
                .on_click(cx.listener(move |this, _, _, cx| this.adjust_awake_minutes(delta, cx)))
        };
        let awake = div()
            .flex()
            .flex_shrink_0()
            .items_center()
            .when(self.i18n.is_rtl(), |d| d.flex_row_reverse())
            .p(px(2.))
            .rounded(px(t.radius_control))
            .bg(t.tile)
            .child(adjust("settings-awake-down", "−15", -15))
            .child(
                div()
                    .flex()
                    .items_center()
                    .justify_center()
                    .whitespace_nowrap()
                    .min_w(px(80.))
                    .h(px(30.))
                    .px(px(8.))
                    .rounded(px(t.radius_control))
                    .bg(t.surface)
                    .text_ui_regular()
                    .font_family(cached_mono_font())
                    .font_features(tabular_num_features())
                    .child(duration),
            )
            .child(adjust("settings-awake-up", "+15", 15));
        let values = [15, 25, 45];
        let selected = values
            .iter()
            .position(|value| *value == self.settings.dimmer_percent)
            .unwrap_or(usize::MAX);
        let dimmer = self
            .settings_row()
            .when(selected == usize::MAX, |d| {
                d.child(
                    div()
                        .text_ui_regular()
                        .child(format!("{}%", self.settings.dimmer_percent)),
                )
            })
            .child(coop_segmented_control(
                "settings-dimmer",
                &["15%", "25%", "45%"],
                selected,
                t,
                cx.listener(move |this, index: &usize, _, cx| {
                    this.persist_edit(cx, |s| s.dimmer_percent = values[*index]);
                }),
            ));
        let mut rows = div().flex().flex_col().w_full();
        for (label, icon, tone, control) in [
            (
                fmt.to_owned(),
                "tool-color-picker",
                IconTileTone::Purple,
                self.format_segments("settings-format", t, cx)
                    .into_any_element(),
            ),
            (
                self.i18n.text("coop.featured.keep_awake"),
                "tool-awake-dimmer",
                IconTileTone::Amber,
                awake.into_any_element(),
            ),
            (
                self.i18n.text("coop.featured.dim_screen"),
                "act-theme-moon",
                IconTileTone::Blue,
                dimmer.into_any_element(),
            ),
            (
                port.to_owned(),
                "tool-port-killer",
                IconTileTone::Amber,
                coop_switch(
                    "set-port-confirm-sw",
                    self.settings.port_confirm_kill,
                    false,
                    t,
                )
                .on_click(cx.listener(|this, _, _, cx| this.toggle_port_confirm_kill(cx)))
                .into_any_element(),
            ),
            (
                utm.to_owned(),
                "act-eraser",
                IconTileTone::Green,
                coop_switch(
                    "set-strip-utm-sw",
                    self.settings.clean_paste_strip_utm,
                    false,
                    t,
                )
                .on_click(cx.listener(|this, _, _, cx| this.toggle_clean_paste_strip_utm(cx)))
                .into_any_element(),
            ),
        ] {
            rows = rows
                .child(coop_inset_divider_rtl(t, self.i18n.is_rtl()))
                .child(
                    self.settings_row()
                        .px(px(18.))
                        .py(px(12.))
                        .justify_between()
                        .child(
                            self.settings_row()
                                .gap(px(16.))
                                .child(coop_list_icon(icon, tone, t))
                                .child(div().text_ui_regular().child(label)),
                        )
                        .child(control),
                );
        }
        rows.child(self.keycast_controls(t, cx))
    }
    pub(crate) fn render_settings_integration_card(
        &self,
        tokens: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let rtl = self.i18n.is_rtl();
        let code = self.i18n.code();
        let desktop_lbl = settings_hint(code, SettingsHint::DesktopShortcut);
        let start_lbl = settings_hint(code, SettingsHint::StartMenuShortcut);
        let clean_lbl = settings_hint(code, SettingsHint::CleanNow);
        let mut list = coop_clipped_list_container(tokens).flex_shrink_0();
        for (index, (title, icon, tone)) in [
            (
                "coop.shell.searchService",
                "tool-omni-search",
                IconTileTone::Amber,
            ),
            (
                "coop.shell.shortcut",
                "tool-file-dialog",
                IconTileTone::Blue,
            ),
            (
                "general.autoStart",
                "tool-awake-dimmer",
                IconTileTone::Green,
            ),
            ("coop.shell.cleanup", "act-eraser", IconTileTone::Purple),
        ]
        .into_iter()
        .enumerate()
        {
            if index > 0 {
                list = list.child(coop_inset_divider_rtl(tokens, rtl));
            }
            let action = match title {
                "coop.shell.searchService" => coop_button(
                    "int-btn-search-svc",
                    self.i18n.text("common.enable"),
                    Some(icon),
                    ButtonKind::Secondary,
                    tokens,
                )
                .on_click(cx.listener(|this, _, _, cx| this.dispatch_host_integration("serve", cx)))
                .into_any_element(),
                "coop.shell.shortcut" => self
                    .settings_row()
                    .gap(px(6.0))
                    .child(
                        coop_button(
                            "int-btn-shortcut-desktop",
                            desktop_lbl,
                            Some(icon),
                            ButtonKind::Secondary,
                            tokens,
                        )
                        .on_click(cx.listener(|this, _, _, cx| {
                            this.dispatch_host_integration("shortcut desktop", cx)
                        })),
                    )
                    .child(
                        coop_button(
                            "int-btn-shortcut-startmenu",
                            start_lbl,
                            None,
                            ButtonKind::Secondary,
                            tokens,
                        )
                        .on_click(cx.listener(|this, _, _, cx| {
                            this.dispatch_host_integration("shortcut start-menu", cx)
                        })),
                    )
                    .into_any_element(),
                "general.autoStart" => {
                    let next_cmd = if self.settings.auto_start_requested {
                        "startup off"
                    } else {
                        "startup on"
                    };
                    coop_switch(
                        "int-sw-autostart",
                        self.settings.auto_start_requested,
                        false,
                        tokens,
                    )
                    .on_click(cx.listener(move |this, _, _, cx| {
                        this.dispatch_host_integration(next_cmd, cx);
                    }))
                    .into_any_element()
                }
                _ => coop_button(
                    "int-btn-cleanup",
                    clean_lbl,
                    Some(icon),
                    ButtonKind::Secondary,
                    tokens,
                )
                .on_click(
                    cx.listener(|this, _, _, cx| this.dispatch_host_integration("cleanup", cx)),
                )
                .into_any_element(),
            };
            list = list.child(
                self.settings_row()
                    .w_full()
                    .justify_between()
                    .px(px(18.0))
                    .py(px(14.0))
                    .child(
                        self.settings_row()
                            .gap(px(16.))
                            .child(coop_list_icon(icon, tone, tokens))
                            .child(div().text_ui_regular().child(self.i18n.text(title))),
                    )
                    .child(action),
            );
        }
        list.child(coop_inset_divider_rtl(tokens, rtl)).child(
            self.settings_row()
                .px(px(18.))
                .py(px(14.))
                .gap(px(16.))
                .child(coop_list_icon(
                    "tool-file-dialog",
                    IconTileTone::Blue,
                    tokens,
                ))
                .child(div().text_ui_regular().child(self.storage_mode_label())),
        )
    }

    pub(crate) fn render_settings_hotkeys_card(
        &self,
        tokens: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let rtl = self.i18n.is_rtl();
        let code = self.i18n.code();
        let mut body = coop_clipped_list_container(tokens)
            .flex_shrink_0()
            .p(px(18.))
            .gap(px(12.))
            .child(
                div()
                    .text_caption_regular()
                    .when(rtl, |d| d.text_right())
                    .text_color(tokens.text_2)
                    .child(self.i18n.text("coop.shell.help")),
            );
        let conflicts = self.settings.detect_hotkey_conflicts();
        let conflicting_keys: std::collections::HashSet<&str> = conflicts
            .iter()
            .flat_map(|c| c.tool_keys.iter().map(String::as_str))
            .collect();
        let conflict_badge = self.i18n.text("coop.shell.conflict");
        let inactive_lbl = settings_hint(code, SettingsHint::HotkeyInactive);
        let active_lbl = settings_hint(code, SettingsHint::HotkeyActive);
        let clear_lbl = settings_hint(code, SettingsHint::HotkeyClear);
        for name in crate::hotkeys::SECTIONS {
            let enabled = self.settings.shortcut_enabled(name);
            let intended = self.settings.intended_shortcut_for(name);
            let effective = self.settings.shortcut_for(name);
            let intended_refs: Vec<_> = intended.iter().map(String::as_str).collect();
            let effective_refs: Vec<_> = effective.iter().map(String::as_str).collect();
            let has_conflict = conflicting_keys.contains(name);
            let is_editing = self.edit_hotkey == Some(name);
            let inactive = enabled && !intended.is_empty() && effective.is_empty();
            let differs = !effective.is_empty() && (!enabled || effective != intended);
            let (pressed, focus) = (tokens.press, tokens.text_2);
            let mut control = div()
                .id(SharedString::from(format!("hk-{name}")))
                .cursor_pointer()
                .tab_index(0)
                .active(move |d| d.bg(pressed))
                .focus_visible(move |d| d.border_color(focus))
                .flex()
                .flex_row()
                .items_center()
                .gap(px(8.0))
                .flex_shrink_0()
                .whitespace_nowrap()
                .rounded(px(tokens.radius_control))
                .when(is_editing, |d| d.border_1().border_color(tokens.text_2))
                .when(is_editing, |d| d.bg(tokens.tile))
                .px(px(10.0))
                .py(px(6.0))
                .text_ui_regular()
                .hover({
                    let bg = tokens.hover;
                    move |d| d.bg(bg)
                })
                .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
                .on_click(
                    cx.listener(move |this, _, window, cx| this.begin_shortcut(name, window, cx)),
                );
            if is_editing {
                control = control.child(self.i18n.text("capture.pressToBind"));
            } else if !enabled || intended_refs.is_empty() {
                control = control.child(self.i18n.text("general.shortcutDisabled"));
            } else {
                control = control.child(coop_keycap_row(&intended_refs, tokens, false));
            }
            let mut right = self.settings_row().flex_shrink_0().gap(px(6.0));
            if has_conflict {
                right = right.child(
                    div()
                        .flex_shrink_0()
                        .whitespace_nowrap()
                        .rounded(px(tokens.radius_control))
                        .px(px(8.0))
                        .py(px(3.0))
                        .bg(tokens.tile)
                        .text_caption_regular()
                        .text_color(tokens.text_2)
                        .child(conflict_badge.clone()),
                );
            } else if inactive {
                right = right.child(
                    div()
                        .flex_shrink_0()
                        .whitespace_nowrap()
                        .rounded(px(tokens.radius_control))
                        .px(px(8.0))
                        .py(px(3.0))
                        .bg(tokens.hover)
                        .text_caption_regular()
                        .text_color(tokens.text_2)
                        .child(inactive_lbl),
                );
            }
            if differs {
                right = right.child(
                    self.settings_row()
                        .flex_shrink_0()
                        .gap(px(4.0))
                        .child(
                            div()
                                .text_caption_regular()
                                .text_color(tokens.text_2)
                                .child(active_lbl),
                        )
                        .child(coop_keycap_row(&effective_refs, tokens, false)),
                );
            }
            right = right.child(control);
            if !intended.is_empty() {
                right = right.child(
                    coop_button(
                        SharedString::from(format!("hk-clear-{name}")),
                        clear_lbl,
                        Some("act-close"),
                        ButtonKind::Ghost,
                        tokens,
                    )
                    .on_click(cx.listener(move |this, _, _, cx| {
                        this.edit_hotkey = None;
                        this.persist_edit(cx, |settings| {
                            settings.set_shortcut(name, Vec::new());
                            settings.enabled_tools.insert(name.into(), false);
                        });
                    })),
                );
            }
            body = body.child(div().h(px(1.)).w_full().bg(tokens.line)).child(
                self.settings_row()
                    .justify_between()
                    .child(div().text_ui_regular().child(self.shortcut_name(name)))
                    .child(right),
            );
        }
        if conflicts.is_empty() {
            body = body.child(
                self.settings_row()
                    .child(
                        div()
                            .size(px(7.0))
                            .rounded(px(4.0))
                            .bg(tokens.status_green()),
                    )
                    .child(
                        div()
                            .text_ui_regular()
                            .child(self.i18n.text("coop.shell.clear")),
                    ),
            );
        }
        for conflict in conflicts {
            let names = conflict
                .tool_keys
                .iter()
                .map(|k| self.shortcut_name(k))
                .collect::<Vec<_>>()
                .join(" / ");
            body = body.child(
                self.settings_row()
                    .rounded(px(tokens.radius_control))
                    .p(px(10.0))
                    .bg(tokens.tile)
                    .child(
                        div()
                            .text_ui_regular()
                            .child(self.i18n.text("coop.shell.conflict")),
                    )
                    .child(coop_keycap_row(
                        &conflict.display.split(" + ").collect::<Vec<_>>(),
                        tokens,
                        false,
                    ))
                    .child(div().text_ui_regular().child(names)),
            );
        }
        body
    }
}

#[cfg(test)]
mod pure_offline_ui_tests {
    use super::*;
    use crate::i18n::LOCALE_SPECS;

    #[test]
    fn pure_offline_strings_cover_all_16_locales() {
        let keys = [
            OfflineText::Title,
            OfflineText::OnHint,
            OfflineText::OffHint,
            OfflineText::EnvLocked,
            OfflineText::ConfigLocked,
            OfflineText::BadgeOn,
            OfflineText::BadgeOff,
        ];
        for spec in LOCALE_SPECS {
            for key in keys {
                let s = offline_text(spec.code, key);
                assert!(!s.trim().is_empty(), "empty text for {}", spec.code);
                if spec.code == "ar" {
                    assert!(
                        s.chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)),
                        "missing Arabic script for {}",
                        spec.code
                    );
                }
            }
        }
    }

    #[test]
    fn memory_mode_strings_cover_all_16_locales() {
        let keys = [
            MemoryModeText::Title,
            MemoryModeText::WarmHint,
            MemoryModeText::DestroyHint,
            MemoryModeText::BadgeWarm,
            MemoryModeText::BadgeDestroy,
        ];
        for spec in LOCALE_SPECS {
            for key in keys {
                let s = memory_mode_text(spec.code, key);
                assert!(!s.trim().is_empty(), "empty memory text for {}", spec.code);
                if spec.code == "ar" {
                    assert!(
                        s.chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)),
                        "missing Arabic script for {}",
                        spec.code
                    );
                }
            }
        }
    }

    #[test]
    fn settings_hints_cover_all_16_locales() {
        let keys = [
            SettingsHint::PortConfirm,
            SettingsHint::StripUtm,
            SettingsHint::DefaultColorFormat,
            SettingsHint::DesktopShortcut,
            SettingsHint::StartMenuShortcut,
            SettingsHint::CleanNow,
            SettingsHint::HotkeyInactive,
            SettingsHint::HotkeyActive,
            SettingsHint::HotkeyClear,
        ];
        for spec in LOCALE_SPECS {
            for key in keys {
                let s = settings_hint(spec.code, key);
                assert!(!s.trim().is_empty(), "empty hint for {}", spec.code);
                if spec.code == "ar" {
                    assert!(
                        s.chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)),
                        "missing Arabic script for {}",
                        spec.code
                    );
                }
            }
        }
    }

    #[test]
    fn settings_blur_theme_propagation_and_safe_integration_contracts() {
        let settings_src = include_str!("settings.rs");
        let sections_src = include_str!("settings_sections.rs");
        let sections_code = sections_src
            .split("#[cfg(test)]")
            .next()
            .unwrap_or(sections_src);

        assert!(
            settings_src.contains("propagate_appearance_to_open_surfaces"),
            "settings theme/language switch must propagate live to open auxiliary windows"
        );
        assert!(
            settings_src.contains("edit_hotkey.take()"),
            "clicking outside hotkey capture in settings must cancel edit_hotkey"
        );
        let clear_block = sections_code
            .split("hk-clear-")
            .nth(1)
            .and_then(|s| s.split("self.shortcut_name").next())
            .unwrap_or("");
        assert!(
            clear_block.contains("edit_hotkey = None"),
            "clearing a hotkey must also exit edit_hotkey mode"
        );
        assert!(
            sections_code.contains("stop_propagation"),
            "hotkey capture box must stop mouse_down propagation so outside click blurs it"
        );
        // Integration is delegated to the owning host over Kernel.v1.
        let shell = include_str!("../shell_view.rs");
        for payload in [
            "shortcut desktop",
            "shortcut start-menu",
            "startup on",
            "startup off",
            "cleanup",
        ] {
            assert!(sections_code.contains(payload) && shell.contains(payload));
        }
        assert!(shell.contains("tool_id: 6,") && shell.contains("\"settings reload\""));
        assert!(!sections_code.contains("RegSetValue") && !sections_code.contains("IShellLink"));
    }
}
