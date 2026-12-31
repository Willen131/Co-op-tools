// Purpose: 16-locale localization and clean status formatting for the Translator/OCR view.
// Entry: text(), format_status(), engine_display_name(), TranslatorStatus, TranslatorText.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/translator_i18n.rs (N-05 WRITE_LOCK).
// Ownership: Self-contained Translator/OCR string table complementing resources/i18n/locales/*.json.
// Thread: Pure read-only lookup functions safe on any thread.
// Failure: Unknown locale codes fall back to English; never exposes pipe paths, job IDs, or filenames.

use std::io;

use crate::i18n::I18nCatalog;
use crate::kernel_ipc::KernelStatus;

#[derive(Debug, Clone, PartialEq, Eq)]
pub(super) enum TranslatorStatus {
    ReadyOffline,
    AlreadyBusy,
    Running,
    Completed(String),
    CompletedAndCopied(String),
    MissingLanguage,
    Cancelled,
    CancelRequested,
    NeedSourceText,
    NeedOnlineConsent,
    OfflineLocked,
    MaxEnginesSelected,
    EngineError(String),
    NeedImagePath,
    Copied,
    LangSettingsOpened,
    LangSettingsFailed,
    ServiceOffline,
    HostBusy,
    ModuleDisabled,
    InvalidRequest,
    Unsupported,
    ActionFailed,
    TimedOut,
    WatchFailed,
}

impl TranslatorStatus {
    pub(super) fn is_ok(&self) -> bool {
        matches!(
            self,
            Self::ReadyOffline
                | Self::Running
                | Self::Completed(_)
                | Self::CompletedAndCopied(_)
                | Self::CancelRequested
                | Self::Cancelled
                | Self::Copied
                | Self::LangSettingsOpened
        )
    }

    pub(super) fn from_kernel_status(status: KernelStatus) -> Self {
        match status {
            KernelStatus::Busy => Self::HostBusy,
            KernelStatus::NotRegistered => Self::ModuleDisabled,
            KernelStatus::InvalidArgument => Self::InvalidRequest,
            KernelStatus::Unsupported => Self::Unsupported,
            _ => Self::ActionFailed,
        }
    }

    pub(super) fn from_io_error(err: &io::Error) -> Self {
        match err.kind() {
            io::ErrorKind::Interrupted => Self::Cancelled,
            io::ErrorKind::TimedOut => Self::TimedOut,
            _ => Self::WatchFailed,
        }
    }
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

fn pick(i18n: &I18nCatalog, row: [&'static str; 16]) -> &'static str {
    row[idx(i18n.code())]
}

#[derive(Debug, Clone, Copy)]
pub(super) enum TranslatorText {
    WindowTitle,
    ModeText,
    ModeImageOcr,
    EngineGlossary,
    EngineWeb,
    EngineIndexTranslate,
    EngineOpenAi,
    AllowOnline,
    AutoCopy,
    SourceLang,
    TargetLang,
    SwapLangs,
    SourceHeader,
    SourcePlaceholder,
    GlossaryHeader,
    GlossaryPlaceholder,
    ImagePathPlaceholder,
    RunTranslate,
    RunOcr,
    RunOverlay,
    EmptyResults,
    BusyResults,
    OverlayPreviewTitle,
    OpenLangSettings,
    PreferredTag,
    EngineErrorPrefix,
    OcrBlocksUnit,
    MissingLangBanner,
    OcrEngineAuto,
}

pub(super) fn window_title(i18n: &I18nCatalog) -> String {
    text(TranslatorText::WindowTitle, i18n).to_string()
}

pub(crate) fn engine_display_name(raw: &str, i18n: &I18nCatalog) -> String {
    match raw.trim().to_ascii_lowercase().as_str() {
        "glossary" => text(TranslatorText::EngineGlossary, i18n).to_string(),
        "web" => text(TranslatorText::EngineWeb, i18n).to_string(),
        "index_translate" => text(TranslatorText::EngineIndexTranslate, i18n).to_string(),
        "google" => "Google".to_string(),
        "deepl" => "DeepL".to_string(),
        "openai" => text(TranslatorText::EngineOpenAi, i18n).to_string(),
        "directml" => "DirectML".to_string(),
        "cpu" => "CPU".to_string(),
        "windows" => "Windows OCR".to_string(),
        "auto" | "" => text(TranslatorText::OcrEngineAuto, i18n).to_string(),
        other => other.to_string(),
    }
}

pub(super) fn lang_display_name(code: &str, i18n: &I18nCatalog) -> &'static str {
    match code {
        "auto" => text(TranslatorText::OcrEngineAuto, i18n),
        "zh-CN" => "简体中文",
        "zh-TW" => "繁體中文",
        "en" => "English",
        "ja" => "日本語",
        "ko" => "한국어",
        "ru" => "Русский",
        "es" => "Español",
        "de" => "Deutsch",
        "fr" => "Français",
        "ar" => "العربية",
        _ => "English",
    }
}

pub(super) fn text(key: TranslatorText, i18n: &I18nCatalog) -> &'static str {
    match key {
        TranslatorText::WindowTitle => pick(i18n, [
            "Co-op Tools · 多引擎并发翻译", "Co-op Tools · 多引擎並行翻譯", "Co-op Tools · Multi-Engine Translator", "Co-op Tools · マルチ翻訳",
            "Co-op Tools · 다중 엔진 번역", "Co-op Tools · Übersetzer", "Co-op Tools · Traducteur", "Co-op Tools · Traductor",
            "Co-op Tools · Traduttore", "Co-op Tools · Tradutor", "Co-op Tools · Переводчик", "Co-op Tools · Tłumacz",
            "Co-op Tools · Çevirmen", "Co-op Tools · Trình dịch", "Co-op Tools · Penerjemah", "Co-op Tools · المترجم متعدد المحركات",
        ]),
        TranslatorText::ModeText => pick(i18n, [
            "文本对照翻译", "文字對照翻譯", "Text Translate", "テキスト翻訳",
            "텍스트 번역", "Textübersetzung", "Traduction texte", "Traducir texto",
            "Traduci testo", "Traduzir texto", "Перевод текста", "Tłumacz tekst",
            "Metin Çevirisi", "Dịch văn bản", "Terjemah Teks", "ترجمة النص",
        ]),
        TranslatorText::ModeImageOcr => pick(i18n, [
            "图像 OCR / 译图", "圖像 OCR / 譯圖", "Image OCR", "画像 OCR / 翻訳",
            "이미지 OCR", "Bild-OCR", "OCR / Image", "OCR de imagen",
            "OCR immagine", "OCR de imagem", "OCR изображения", "OCR obrazu",
            "Görsel OCR", "OCR hình ảnh", "OCR Gambar", "التعرف على الصور",
        ]),
        TranslatorText::EngineGlossary => pick(i18n, [
            "离线词表", "離線詞表", "Glossary", "オフライン用語集",
            "오프라인 용어집", "Glossar", "Glossaire", "Glosario",
            "Glossario", "Glossário", "Глоссарий", "Słownik",
            "Sözlük", "Từ điển", "Glosarium", "قاموس محلي",
        ]),
        TranslatorText::EngineWeb => pick(i18n, [
            "免密钥双通道", "免金鑰雙通道", "Web Auto", "Web 自動",
            "웹 자동", "Web Auto", "Web Auto", "Web Auto",
            "Web Auto", "Web Auto", "Веб-авто", "Web Auto",
            "Web Oto", "Web Tự động", "Web Oto", "ويب تلقائي",
        ]),
        TranslatorText::EngineIndexTranslate => pick(i18n, [
            "Index 9B", "Index 9B", "Index 9B", "Index 9B",
            "Index 9B", "Index 9B", "Index 9B", "Index 9B",
            "Index 9B", "Index 9B", "Index 9B", "Index 9B",
            "Index 9B", "Index 9B", "Index 9B", "Index 9B",
        ]),
        TranslatorText::EngineOpenAi => pick(i18n, [
            "OpenAI", "OpenAI", "OpenAI", "OpenAI",
            "OpenAI", "OpenAI", "OpenAI", "OpenAI",
            "OpenAI", "OpenAI", "OpenAI", "OpenAI",
            "OpenAI", "OpenAI", "OpenAI", "OpenAI",
        ]),
        TranslatorText::AllowOnline => pick(i18n, [
            "允许在线发送", "允許線上傳送", "Allow Online", "オンライン送信を許可",
            "온라인 전송 허용", "Online erlauben", "Autoriser en ligne", "Permitir en línea",
            "Consenti online", "Permitir online", "Разрешить онлайн", "Zezwól online",
            "Çevrimiçine izin ver", "Cho phép trực tuyến", "Izinkan daring", "السماح بالاتصال",
        ]),
        TranslatorText::AutoCopy => pick(i18n, [
            "译后自动复制", "譯後自動複製", "Auto-copy", "翻訳後コピー",
            "번역 후 자동 복사", "Auto-Kopie", "Copie auto", "Autocopiar",
            "Copia auto", "Cópia auto", "Автокопия", "Autokopia",
            "Oto kopyala", "Tự sao chép", "Salin otomatis", "نسخ تلقائي",
        ]),
        TranslatorText::SourceLang => pick(i18n, [
            "源语种", "來源語種", "Source", "原文言語",
            "원본 언어", "Quelle", "Source", "Origen",
            "Origine", "Origem", "Источник", "Źródło",
            "Kaynak", "Nguồn", "Sumber", "المصدر",
        ]),
        TranslatorText::TargetLang => pick(i18n, [
            "目标语种", "目標語種", "Target", "訳文言語",
            "대상 언어", "Ziel", "Cible", "Destino",
            "Destinazione", "Destino", "Цель", "Cel",
            "Hedef", "Đích", "Target", "الهدف",
        ]),
        TranslatorText::SwapLangs => pick(i18n, [
            "互换", "互換", "Swap", "入替",
            "바꾸기", "Tausch", "Inverser", "Cambiar",
            "Scambia", "Trocar", "Поменять", "Zamień",
            "Değiştir", "Đảo", "Tukar", "تبديل",
        ]),
        TranslatorText::SourceHeader => pick(i18n, [
            "源文本（Ctrl+Enter 翻译）", "來源文字（Ctrl+Enter 翻譯）", "Source text (Ctrl+Enter)", "原文（Ctrl+Enter で翻訳）",
            "원문 (Ctrl+Enter로 번역)", "Quelltext (Strg+Enter)", "Texte source (Ctrl+Entrée)", "Texto origen (Ctrl+Enter)",
            "Testo di origine (Ctrl+Invio)", "Texto de origem (Ctrl+Enter)", "Исходный текст (Ctrl+Enter)", "Tekst źródłowy (Ctrl+Enter)",
            "Kaynak metin (Ctrl+Enter)", "Văn bản nguồn (Ctrl+Enter)", "Teks sumber (Ctrl+Enter)", "النص المصدر (Ctrl+Enter)",
        ]),
        TranslatorText::SourcePlaceholder => pick(i18n, [
            "在此输入文本，默认走本地词表，不外传用户数据...", "在此輸入文字，預設使用本地詞表，不外傳資料...", "Type text here (offline glossary by default)...", "テキストを入力（既定ではローカル用語集のみ使用）...",
            "텍스트 입력 (기본값은 오프라인 용어집)...", "Text hier eingeben (standardmäßig lokales Glossar)...", "Saisissez du texte (glossaire hors ligne par défaut)...", "Escribe texto aquí (glosario local por defecto)...",
            "Scrivi il testo qui (glossario offline predefinito)...", "Digite o texto aqui (glossário offline por padrão)...", "Введите текст (по умолчанию локальный глоссарий)...", "Wpisz tekst (domyślnie lokalny słownik)...",
            "Metni buraya yazın (varsayılan çevrimdışı sözlük)...", "Nhập văn bản (mặc định dùng từ điển ngoại tuyến)...", "Ketik teks di sini (glosarium luring bawaan)...", "اكتب النص هنا (يستخدم القاموس المحلي افتراضياً)...",
        ]),
        TranslatorText::GlossaryHeader => pick(i18n, [
            "离线词表（每行 KEY=VALUE）", "離線詞表（每行 KEY=VALUE）", "Offline Glossary (KEY=VALUE per line)", "オフライン用語集（1行ごとに KEY=VALUE）",
            "오프라인 용어집 (줄마다 KEY=VALUE)", "Offline-Glossar (KEY=VALUE pro Zeile)", "Glossaire hors ligne (KEY=VALUE par ligne)", "Glosario local (KEY=VALUE por línea)",
            "Glossario offline (KEY=VALUE per riga)", "Glossário offline (KEY=VALUE por linha)", "Офлайн-глоссарий (KEY=VALUE на строку)", "Słownik offline (KEY=VALUE w linii)",
            "Çevrimdışı sözlük (satır başına KEY=VALUE)", "Từ điển ngoại tuyến (mỗi dòng KEY=VALUE)", "Glosarium luring (KEY=VALUE per baris)", "القاموس المحلي (KEY=VALUE في كل سطر)",
        ]),
        TranslatorText::GlossaryPlaceholder => pick(i18n, [
            "HELLO=你好", "HELLO=你好", "HELLO=Hello", "HELLO=こんにちは",
            "HELLO=안녕하세요", "HELLO=Hallo", "HELLO=Bonjour", "HELLO=Hola",
            "HELLO=Ciao", "HELLO=Olá", "HELLO=Привет", "HELLO=Cześć",
            "HELLO=Merhaba", "HELLO=Xin chào", "HELLO=Halo", "HELLO=مرحباً",
        ]),
        TranslatorText::ImagePathPlaceholder => pick(i18n, [
            "输入本地图像路径（PNG / JPG / BMP / WebP）...", "輸入本地圖像路徑（PNG / JPG / BMP / WebP）...", "Enter local image path (PNG / JPG / BMP / WebP)...", "ローカル画像パスを入力（PNG / JPG / BMP / WebP）...",
            "로컬 이미지 경로 입력 (PNG / JPG / BMP / WebP)...", "Lokalen Bildpfad eingeben (PNG / JPG / BMP / WebP)...", "Chemin d'image locale (PNG / JPG / BMP / WebP)...", "Ruta de imagen local (PNG / JPG / BMP / WebP)...",
            "Percorso immagine locale (PNG / JPG / BMP / WebP)...", "Caminho da imagem local (PNG / JPG / BMP / WebP)...", "Путь к локальному изображению (PNG / JPG / BMP / WebP)...", "Ścieżka lokalnego obrazu (PNG / JPG / BMP / WebP)...",
            "Yerel görsel yolu girin (PNG / JPG / BMP / WebP)...", "Nhập đường dẫn ảnh cục bộ (PNG / JPG / BMP / WebP)...", "Masukkan jalur gambar lokal (PNG / JPG / BMP / WebP)...", "أدخل مسار صورة محلية (PNG / JPG / BMP / WebP)...",
        ]),
        TranslatorText::RunTranslate => pick(i18n, [
            "并发翻译", "並行翻譯", "Translate", "翻訳する",
            "번역", "Übersetzen", "Traduire", "Traducir",
            "Traduci", "Traduzir", "Перевести", "Tłumacz",
            "Çevir", "Dịch", "Terjemahkan", "ترجمة",
        ]),
        TranslatorText::RunOcr => pick(i18n, [
            "离线识字", "離線識字", "Offline OCR", "オフライン OCR",
            "오프라인 OCR", "Offline-OCR", "OCR hors ligne", "OCR sin conexión",
            "OCR offline", "OCR offline", "Офлайн OCR", "OCR offline",
            "Çevrimdışı OCR", "OCR ngoại tuyến", "OCR Luring", "استخراج النص",
        ]),
        TranslatorText::RunOverlay => pick(i18n, [
            "原位译图", "原位譯圖", "Overlay Translate", "画像内翻訳",
            "이미지 번역", "Bildübersetzung", "Traduire sur l'image", "Traducir en imagen",
            "Traduci su immagine", "Traduzir na imagem", "Перевод на изображении", "Tłumacz na obrazie",
            "Görsel üstü çeviri", "Dịch trên ảnh", "Terjemah di gambar", "ترجمة على الصورة",
        ]),
        TranslatorText::EmptyResults => pick(i18n, [
            "翻译与识字结果将在此多引擎并排展示", "翻譯與識字結果將在此多引擎並排顯示", "Multi-engine translation & OCR results appear here", "翻訳・OCR 結果がここに表示されます",
            "번역 및 OCR 결과가 여기에 표시됩니다", "Übersetzungs- und OCR-Ergebnisse erscheinen hier", "Les résultats de traduction et d'OCR apparaissent ici", "Los resultados de traducción y OCR aparecerán aquí",
            "I risultati di traduzione e OCR appariranno qui", "Os resultados de tradução e OCR aparecerão aqui", "Результаты перевода и OCR появятся здесь", "Wyniki tłumaczenia i OCR pojawią się tutaj",
            "Çeviri ve OCR sonuçları burada görünür", "Kết quả dịch và OCR sẽ hiển thị tại đây", "Hasil terjemahan & OCR akan tampil di sini", "ستظهر نتائج الترجمة والتعرف على النص هنا",
        ]),
        TranslatorText::BusyResults => pick(i18n, [
            "正在处理识字与并发翻译，请稍候...", "正在處理識字與並行翻譯，請稍候...", "Processing translation and OCR...", "翻訳と OCR を処理しています...",
            "번역 및 OCR 처리 중...", "Übersetzung und OCR werden verarbeitet...", "Traitement de la traduction et de l'OCR...", "Procesando traducción y OCR...",
            "Elaborazione traduzione e OCR in corso...", "Processando tradução e OCR...", "Выполняется перевод и распознавание...", "Przetwarzanie tłumaczenia i OCR...",
            "Çeviri ve OCR işleniyor...", "Đang xử lý dịch và OCR...", "Memproses terjemahan dan OCR...", "جارٍ معالجة الترجمة والتعرف على النص...",
        ]),
        TranslatorText::OverlayPreviewTitle => pick(i18n, [
            "1:1 原位译图覆盖预览", "1:1 原位譯圖覆蓋預覽", "In-Place Overlay Preview", "画像内翻訳プレビュー",
            "이미지 오버레이 미리보기", "Überlagerungsvorschau", "Aperçu superposé", "Vista previa superpuesta",
            "Anteprima sovrapposta", "Prévia sobreposta", "Предпросмотр перевода на изображении", "Podgląd nakładki tłumaczenia",
            "Görsel üstü önizleme", "Xem trước ảnh đã dịch", "Pratinjau terjemahan gambar", "معاينة الترجمة على الصورة",
        ]),
        TranslatorText::OpenLangSettings => pick(i18n, [
            "打开语言设置", "開啟語言設定", "Language Settings", "言語設定を開く",
            "언어 설정 열기", "Spracheinstellungen", "Paramètres de langue", "Ajustes de idioma",
            "Impostazioni lingua", "Idioma do sistema", "Настройки языка", "Ustawienia języka",
            "Dil Ayarları", "Cài đặt ngôn ngữ", "Pengaturan Bahasa", "إعدادات اللغة",
        ]),
        TranslatorText::PreferredTag => pick(i18n, [
            "首选", "首選", "Preferred", "優先",
            "기본", "Bevorzugt", "Préféré", "Preferido",
            "Preferito", "Preferido", "Основной", "Preferowany",
            "Tercih edilen", "Ưu tiên", "Utama", "المفضّل",
        ]),
        TranslatorText::EngineErrorPrefix => pick(i18n, [
            "翻译失败", "翻譯失敗", "Translation failed", "翻訳失敗",
            "번역 실패", "Übersetzung fehlgeschlagen", "Échec de traduction", "Error de traducción",
            "Traduzione non riuscita", "Falha na tradução", "Ошибка перевода", "Błąd tłumaczenia",
            "Çeviri başarısız", "Dịch thất bại", "Terjemahan gagal", "فشلت الترجمة",
        ]),
        TranslatorText::OcrBlocksUnit => pick(i18n, [
            "块", "區塊", "blocks", "ブロック",
            "블록", "Blöcke", "blocs", "bloques",
            "blocchi", "blocos", "бл.", "bloki",
            "blok", "khối", "blok", "كتل",
        ]),
        TranslatorText::MissingLangBanner => pick(i18n, [
            "缺少系统 OCR 语言包，请在 Windows 语言设置中安装对应语言", "缺少系統 OCR 語言套件，請在 Windows 語言設定中安裝", "Windows OCR language pack is missing; install it in Language Settings", "Windows OCR 言語パックが不足しています。言語設定から追加してください",
            "Windows OCR 언어 팩이 없습니다. 언어 설정에서 설치하세요", "Windows-OCR-Sprachpaket fehlt; bitte in den Spracheinstellungen installieren", "Pack de langue OCR Windows manquant ; installez-le dans les paramètres", "Falta el paquete de idioma OCR de Windows; instálalo en Ajustes",
            "Pacchetto lingua OCR di Windows mancante; installalo nelle Impostazioni", "Pacote de idioma OCR do Windows ausente; instale nas Configurações", "Отсутствует языковой пакет Windows OCR; установите его в настройках", "Brak pakietu językowego Windows OCR; zainstaluj go w ustawieniach",
            "Windows OCR dil paketi eksik; Dil Ayarlarından yükleyin", "Thiếu gói ngôn ngữ Windows OCR; hãy cài đặt trong phần Ngôn ngữ", "Paket bahasa Windows OCR tidak ditemukan; pasang di Pengaturan Bahasa", "حزمة لغة Windows OCR مفقودة؛ يرجى تثبيتها من إعدادات اللغة",
        ]),
        TranslatorText::OcrEngineAuto => pick(i18n, [
            "自动", "自動", "Auto", "自動",
            "자동", "Auto", "Auto", "Auto",
            "Auto", "Auto", "Авто", "Auto",
            "Otomatik", "Tự động", "Otomatis", "تلقائي",
        ]),
    }
}

pub(crate) fn friendly_engine_error(error_code: &str, i18n: &I18nCatalog) -> &'static str {
    let code = error_code.trim().to_ascii_lowercase();
    match code.as_str() {
        "offline" => pick(i18n, [
            "当前处于纯离线锁定或未开启在线发送，已阻止联网请求",
            "目前處於純離線鎖定或未開啟線上傳送，已阻擋聯網請求",
            "Online translation is blocked by local-only mode or missing permission.",
            "完全オフライン固定またはオンライン未許可のため送信を停止しました",
            "오프라인 잠금 또는 온라인 미허용으로 요청이 차단되었습니다",
            "Durch Offline-Sperre oder deaktivierte Online-Freigabe blockiert",
            "Bloqué par le verrouillage hors ligne ou le consentement désactivé",
            "Bloqueado por modo sin conexión o sin permiso en línea",
            "Traduzione online bloccata perché è attiva la modalità solo locale o manca il consenso.",
            "Tradução online bloqueada pelo modo somente local ou por falta de permissão.",
            "Заблокировано офлайн-режимом или не включено разрешение онлайн",
            "Tłumaczenie online zablokowane z powodu trybu lokalnego lub braku zgody.",
            "Çevrimdışı kilit veya kapalı çevrimiçi izin nedeniyle engellendi",
            "Bị chặn do khóa ngoại tuyến hoặc chưa bật gửi trực tuyến",
            "Diblokir oleh kunci luring atau izin daring belum aktif",
            "تم الحظر بسبب قفل عدم الاتصال أو عدم تفعيل الإرسال عبر الإنترنت",
        ]),
        "openai_key_required" => pick(i18n, [
            "未配置 OpenAI 密钥：请前往设置保存 OpenAI API Key 后重试",
            "未設定 OpenAI 金鑰：請前往設定儲存 OpenAI API Key 後重試",
            "OpenAI API key missing — configure it in Settings and retry",
            "OpenAI API キー未設定：設定でキーを保存して再試行してください",
            "OpenAI API 키가 없습니다. 설정에서 키를 저장 후 다시 시도하세요",
            "OpenAI-API-Schlüssel fehlt — bitte in den Einstellungen hinterlegen",
            "Clé API OpenAI manquante — configurez-la dans les Paramètres",
            "Falta la clave API de OpenAI; configúrala en Ajustes",
            "Chiave API OpenAI mancante: configurala nelle Impostazioni",
            "Chave de API OpenAI ausente — configure nas Configurações",
            "Не задан ключ OpenAI API — добавьте его в настройках",
            "Brak klucza API OpenAI — skonfiguruj go w Ustawieniach",
            "OpenAI API anahtarı eksik — Ayarlar'dan ekleyip tekrar deneyin",
            "Thiếu khóa API OpenAI — hãy cấu hình trong Cài đặt",
            "Kunci API OpenAI belum diatur — simpan di Pengaturan lalu coba lagi",
            "مفتاح OpenAI API مفقود — يرجى إعداده في الإعدادات ثم المحاولة",
        ]),
        "deepl_key_required" => pick(i18n, [
            "未配置 DeepL 密钥：请前往设置保存 DeepL API Key 后重试",
            "未設定 DeepL 金鑰：請前往設定儲存 DeepL API Key 後重試",
            "DeepL API key missing — configure it in Settings and retry",
            "DeepL API キー未設定：設定でキーを保存して再試行してください",
            "DeepL API 키가 없습니다. 설정에서 키를 저장 후 다시 시도하세요",
            "DeepL-API-Schlüssel fehlt — bitte in den Einstellungen hinterlegen",
            "Clé API DeepL manquante — configurez-la dans les Paramètres",
            "Falta la clave API de DeepL; configúrala en Ajustes",
            "Chiave API DeepL mancante: configurala nelle Impostazioni",
            "Chave de API DeepL ausente — configure nas Configurações",
            "Не задан ключ DeepL API — добавьте его в настройках",
            "Brak klucza API DeepL — skonfiguruj go w Ustawieniach",
            "DeepL API anahtarı eksik — Ayarlar'dan ekleyip tekrar deneyin",
            "Thiếu khóa API DeepL — hãy cấu hình trong Cài đặt",
            "Kunci API DeepL belum diatur — simpan di Pengaturan lalu coba lagi",
            "مفتاح DeepL API مفقود — يرجى إعداده في الإعدادات ثم المحاولة",
        ]),
        "key_invalid" | "http_401" | "http_403" => pick(i18n, [
            "API 密钥无效或无访问权限，请检查设置中的密钥配置",
            "API 金鑰無效或無存取權限，請檢查設定中的金鑰設定",
            "API key is invalid or unauthorized — check your key in Settings",
            "API キーが無効か権限がありません。設定を確認してください",
            "API 키가 올바르지 않거나 권한이 없습니다. 설정을 확인하세요",
            "API-Schlüssel ungültig oder nicht autorisiert — bitte prüfen",
            "Clé API invalide ou non autorisée — vérifiez vos paramètres",
            "Clave API no válida o sin autorización; revísala en Ajustes",
            "Chiave API non valida o non autorizzata: verifica le Impostazioni",
            "Chave de API inválida ou não autorizada — verifique nas Configurações",
            "Неверный ключ API или нет доступа — проверьте настройки",
            "Nieprawidłowy klucz API lub brak uprawnień — sprawdź ustawienia",
            "API anahtarı geçersiz veya yetkisiz — Ayarlar'ı kontrol edin",
            "Khóa API không hợp lệ hoặc không có quyền — kiểm tra Cài đặt",
            "Kunci API tidak valid atau ditolak — periksa Pengaturan",
            "مفتاح API غير صالح أو غير مصرح به — تحقق من الإعدادات",
        ]),
        "http_429" => pick(i18n, [
            "请求过于频繁（已触发限流），请稍后重试或切换其他引擎",
            "請求過於頻繁（已觸發限流），請稍後重試或切換其他引擎",
            "Rate limited (HTTP 429) — please retry shortly or switch engines",
            "リクエスト上限に達しました。しばらくしてから再試行してください",
            "요청 한도 초과 — 잠시 후 다시 시도하거나 다른 엔진을 선택하세요",
            "Anfragelimit erreicht — bitte kurz warten oder Engine wechseln",
            "Limite de requêtes atteinte — réessayez plus tard ou changez de moteur",
            "Límite de solicitudes alcanzado; inténtalo de nuevo más tarde",
            "Limite di richieste raggiunto: riprova tra poco o cambia motore",
            "Limite de requisições atingido — tente novamente em breve",
            "Превышен лимит запросов — повторите позже или смените движок",
            "Przekroczono limit zapytań — spróbuj później lub zmień silnik",
            "İstek sınırı aşıldı — biraz sonra tekrar deneyin veya motor değiştirin",
            "Quá nhiều yêu cầu — vui lòng thử lại sau hoặc đổi bộ dịch",
            "Batas permintaan tercapai — coba lagi nanti atau ganti mesin",
            "تم تجاوز حد الطلبات — يرجى المحاولة لاحقاً أو تبديل المحرك",
        ]),
        "glossary_miss" | "offline_or_glossary_miss" => pick(i18n, [
            "本地离线词表未命中：可在左侧补充 KEY=VALUE 词条，或勾选在线引擎",
            "本地離線詞表未命中：可在左側補充 KEY=VALUE 詞條，或勾選線上引擎",
            "No local glossary match — add KEY=VALUE entries or enable an online engine",
            "ローカル用語集に一致なし：KEY=VALUE を追加するかオンラインを有効化",
            "로컬 용어집에 일치 항목 없음 — KEY=VALUE 추가 또는 온라인 엔진 선택",
            "Kein Glossar-Treffer — KEY=VALUE ergänzen oder Online-Engine wählen",
            "Aucune entrée dans le glossaire — ajoutez KEY=VALUE ou un moteur en ligne",
            "Sin coincidencias en glosario local — añade KEY=VALUE o activa motor en línea",
            "Nessuna voce nel glossario locale — aggiungi KEY=VALUE o un motore online",
            "Sem correspondência no glossário — adicione KEY=VALUE ou ative um motor online",
            "Нет совпадений в глоссарии — добавьте KEY=VALUE или выберите онлайн-движок",
            "Brak dopasowania w słowniku — dodaj KEY=VALUE lub włącz silnik online",
            "Yerel sözlükte eşleşme yok — KEY=VALUE ekleyin veya çevrimiçi motor seçin",
            "Không khớp từ điển cục bộ — thêm KEY=VALUE hoặc bật bộ dịch trực tuyến",
            "Tidak cocok di glosarium lokal — tambah KEY=VALUE atau aktifkan mesin daring",
            "لا يوجد تطابق في القاموس المحلي — أضف KEY=VALUE أو فعّل محركاً عبر الإنترنت",
        ]),
        "network_unavailable" | "connection_failed" => pick(i18n, [
            "网络连接不可用，请检查网络或代理设置后重试",
            "網路連線不可用，請檢查網路或代理設定後重試",
            "Network unavailable — check your connection or proxy and retry",
            "ネットワークに接続できません。接続やプロキシを確認してください",
            "네트워크에 연결할 수 없습니다. 연결 또는 프록시를 확인하세요",
            "Netzwerk nicht erreichbar — Verbindung oder Proxy prüfen",
            "Réseau indisponible — vérifiez votre connexion ou proxy",
            "Red no disponible — revisa tu conexión o proxy",
            "Rete non disponibile — controlla connessione o proxy",
            "Rede indisponível — verifique a conexão ou proxy",
            "Сеть недоступна — проверьте подключение или прокси",
            "Sieć niedostępna — sprawdź połączenie lub proxy",
            "Ağ kullanılamıyor — bağlantınızı veya proxy ayarını kontrol edin",
            "Mạng không khả dụng — kiểm tra kết nối hoặc proxy",
            "Jaringan tidak tersedia — periksa koneksi atau proxy",
            "الشبكة غير متاحة — تحقق من الاتصال أو الوكيل ثم حاول مجدداً",
        ]),
        "batch_limit" => pick(i18n, [
            "单次文本超出引擎长度上限，请分段后翻译",
            "單次文字超出引擎長度上限，請分段後翻譯",
            "Text exceeds single-request limit — split into shorter segments",
            "文字数が上限を超えています。分割して翻訳してください",
            "요청 길이 제한 초과 — 텍스트를 나누어 번역하세요",
            "Text überschreitet das Limit — bitte in Abschnitte teilen",
            "Texte trop long pour une requête — divisez-le en segments",
            "El texto supera el límite por solicitud; divídelo en partes",
            "Testo oltre il limite per richiesta: dividilo in parti",
            "Texto excede o limite por envio — divida em trechos menores",
            "Текст превышает лимит запроса — разбейте на части",
            "Tekst przekracza limit zapytania — podziel go na fragmenty",
            "Metin tek istek sınırını aşıyor — bölerek çevirin",
            "Văn bản vượt giới hạn một lượt — hãy chia nhỏ để dịch",
            "Teks melebihi batas permintaan — bagi menjadi beberapa bagian",
            "النص يتجاوز حد الطلب الواحد — يرجى تقسيمه لأجزاء أصغر",
        ]),
        "cancelled" => format_status_cancelled(i18n),
        other if other.starts_with("http_5") => pick(i18n, [
            "翻译服务暂时不可用，请稍后重试或切换其他引擎",
            "翻譯服務暫時無法使用，請稍後重試或切換其他引擎",
            "Translation service temporarily unavailable — retry or switch engines",
            "翻訳サービスが一時的に利用できません。再試行してください",
            "번역 서비스가 일시적으로 불안정합니다. 잠시 후 다시 시도하세요",
            "Übersetzungsdienst vorübergehend nicht erreichbar — bitte erneut versuchen",
            "Service de traduction temporairement indisponible — réessayez plus tard",
            "Servicio de traducción no disponible temporalmente — inténtalo luego",
            "Servizio di traduzione temporaneamente non disponibile",
            "Serviço de tradução temporariamente indisponível",
            "Сервис перевода временно недоступен — повторите позже",
            "Usługa tłumaczenia tymczasowo niedostępna — spróbuj później",
            "Çeviri hizmeti geçici olarak kullanılamıyor — sonra tekrar deneyin",
            "Dịch vụ dịch tạm thời gián đoạn — hãy thử lại sau",
            "Layanan terjemahan sementara tidak tersedia — coba lagi nanti",
            "خدمة الترجمة غير متاحة مؤقتاً — حاول لاحقاً أو بدّل المحرك",
        ]),
        other if other.starts_with("http_") || other.contains("winhttp") => pick(i18n, [
            "网络或远端接口返回异常，请检查网络后重试",
            "網路或遠端介面回傳異常，請檢查網路後重試",
            "Network or remote service error — check connection and retry",
            "通信またはサーバーエラーが発生しました。再試行してください",
            "네트워크 또는 원격 서비스 오류가 발생했습니다",
            "Netzwerk- oder Dienstfehler — bitte Verbindung prüfen",
            "Erreur réseau ou distante — vérifiez la connexion et réessayez",
            "Error de red o servicio remoto — revisa la conexión",
            "Errore di rete o del servizio remoto — riprova",
            "Erro de rede ou serviço remoto — verifique a conexão",
            "Ошибка сети или удалённого сервиса — проверьте соединение",
            "Błąd sieci lub zdalnej usługi — sprawdź połączenie",
            "Ağ veya uzak hizmet hatası — bağlantıyı kontrol edin",
            "Lỗi mạng hoặc dịch vụ từ xa — kiểm tra kết nối",
            "Kesalahan jaringan atau layanan jarak jauh — coba lagi",
            "خطأ في الشبكة أو الخدمة البعيدة — تحقق من الاتصال",
        ]),
        "translation_count" | "empty_translation" | "response_limit" | "invalid_response" => pick(i18n, [
            "译文结果解析异常，请重试或切换其他翻译引擎",
            "譯文結果解析異常，請重試或切換其他翻譯引擎",
            "Unexpected translation response — retry or try another engine",
            "翻訳結果の解析に失敗しました。再試行またはエンジン変更をお試しください",
            "번역 응답 형식이 올바르지 않습니다. 다시 시도하거나 엔진을 바꾸세요",
            "Unerwartete Antwort des Dienstes — erneut versuchen oder Engine wechseln",
            "Réponse de traduction inattendue — réessayez ou changez de moteur",
            "Respuesta inesperada del servicio — reintenta o cambia de motor",
            "Risposta di traduzione imprevista — riprova o cambia motore",
            "Resposta inesperada do serviço — tente novamente ou troque o motor",
            "Неожиданный ответ сервиса — повторите или смените движок",
            "Nieoczekiwana odpowiedź usługi — ponów lub zmień silnik",
            "Beklenmeyen çeviri yanıtı — tekrar deneyin veya motor değiştirin",
            "Phản hồi dịch bất thường — thử lại hoặc đổi bộ dịch",
            "Respons terjemahan tidak terduga — coba lagi atau ganti mesin",
            "استجابة ترجمة غير متوقعة — أعد المحاولة أو بدّل المحرك",
        ]),
        _ => text(TranslatorText::EngineErrorPrefix, i18n),
    }
}

fn format_status_cancelled(i18n: &I18nCatalog) -> &'static str {
    pick(i18n, [
        "任务已取消", "工作已取消", "Task cancelled", "タスクをキャンセルしました",
        "작업이 취소되었습니다", "Aufgabe abgebrochen", "Tâche annulée", "Tarea cancelada",
        "Attività annullata", "Tarefa cancelada", "Задача отменена", "Zadanie anulowane",
        "Görev iptal edildi", "Đã hủy tác vụ", "Tugas dibatalkan", "تم إلغاء المهمة",
    ])
}

pub(super) fn format_status(status: &TranslatorStatus, i18n: &I18nCatalog) -> String {
    match status {
        TranslatorStatus::ReadyOffline => pick(i18n, [
            "默认纯离线词表模式 · 在线翻译需显式开启并确认",
            "預設純離線詞表模式 · 線上翻譯需顯式開啟並確認",
            "Offline glossary by default · Enable online engines explicitly",
            "既定はオフライン用語集モード · オンライン翻訳は手動で有効化",
            "기본 오프라인 용어집 모드 · 온라인 번역은 직접 허용 필요",
            "Standardmäßig lokales Glossar · Online-Übersetzung manuell aktivieren",
            "Mode glossaire hors ligne par défaut · Activez l'option en ligne si besoin",
            "Glosario sin conexión por defecto · Activa traducción en línea manualmente",
            "Glossario offline predefinito · Abilita la traduzione online esplicitamente",
            "Glossário offline por padrão · Ative a tradução online manualmente",
            "По умолчанию локальный глоссарий · Онлайн-перевод включается вручную",
            "Domyślnie lokalny słownik · Tłumaczenie online wymaga zgody",
            "Varsayılan çevrimdışı sözlük · Çevrimiçi çeviriyi açıkça etkinleştirin",
            "Mặc định từ điển ngoại tuyến · Bật trực tuyến khi cần gửi dữ liệu",
            "Mode glosarium luring bawaan · Aktifkan daring secara manual",
            "الوضع الافتراضي للقاموس المحلي · يلزم تفعيل الاتصال للترجمة عبر الإنترنت",
        ])
        .to_string(),
        TranslatorStatus::AlreadyBusy => pick(i18n, [
            "已有任务在执行中，请先等待或取消", "已有工作執行中，請先等待或取消", "A task is already running; wait or cancel first", "処理中のタスクがあります。完了またはキャンセルしてください",
            "이미 실행 중인 작업이 있습니다", "Eine Aufgabe läuft bereits; warten oder abbrechen", "Une tâche est déjà en cours", "Ya hay una tarea en curso",
            "Attività già in corso; attendi o annulla", "Já existe uma tarefa em andamento", "Задача уже выполняется; дождитесь или отмените", "Zadanie jest już w toku",
            "Zaten çalışan bir görev var", "Đang có tác vụ chạy, vui lòng chờ hoặc hủy", "Tugas masih berjalan; tunggu atau batalkan", "هناك مهمة قيد التشغيل بالفعل؛ انتظر أو قم بالإلغاء",
        ])
        .to_string(),
        TranslatorStatus::Running => text(TranslatorText::BusyResults, i18n).to_string(),
        TranslatorStatus::Completed(engine) => {
            let eng = engine_display_name(engine, i18n);
            pick(i18n, [
                "完成 · 选中引擎：{e}", "完成 · 使用引擎：{e}", "Completed · Engine: {e}", "完了 · エンジン：{e}",
                "완료 · 엔진: {e}", "Fertig · Engine: {e}", "Terminé · Moteur : {e}", "Completado · Motor: {e}",
                "Completato · Motore: {e}", "Concluído · Motor: {e}", "Готово · Движок: {e}", "Gotowe · Silnik: {e}",
                "Tamamlandı · Motor: {e}", "Hoàn tất · Bộ dịch: {e}", "Selesai · Mesin: {e}", "اكتمل · المحرك: {e}",
            ])
            .replace("{e}", &eng)
        }
        TranslatorStatus::CompletedAndCopied(engine) => {
            let eng = engine_display_name(engine, i18n);
            pick(i18n, [
                "完成并已复制 · {e}", "完成並已複製 · {e}", "Done & copied · {e}", "完了・コピー済み · {e}",
                "완료 및 복사됨 · {e}", "Fertig & kopiert · {e}", "Terminé et copié · {e}", "Listo y copiado · {e}",
                "Fatto e copiato · {e}", "Concluído e copiado · {e}", "Готово и скопировано · {e}", "Gotowe i skopiowane · {e}",
                "Tamamlandı ve kopyalandı · {e}", "Xong và đã sao chép · {e}", "Selesai & disalin · {e}", "اكتمل وتم النسخ · {e}",
            ])
            .replace("{e}", &eng)
        }
        TranslatorStatus::MaxEnginesSelected => pick(i18n, [
            "单次最多同时启用 4 个翻译引擎", "單次最多同時啟用 4 個翻譯引擎", "Select up to 4 translation engines at once", "同時に選択できるエンジンは最大 4 つです",
            "한 번에 최대 4개의 엔진을 선택할 수 있습니다", "Maximal 4 Engines gleichzeitig wählbar", "4 moteurs maximum à la fois", "Máximo 4 motores a la vez",
            "Massimo 4 motori alla volta", "Máximo de 4 motores por vez", "Можно выбрать до 4 движков одновременно", "Maksymalnie 4 silniki naraz",
            "En fazla 4 motor aynı anda seçilebilir", "Chọn tối đa 4 bộ dịch cùng lúc", "Maksimal 4 mesin sekaligus", "يمكن اختيار 4 محركات كحد أقصى",
        ])
        .to_string(),
        TranslatorStatus::EngineError(code) => friendly_engine_error(code, i18n).to_string(),
        TranslatorStatus::MissingLanguage => text(TranslatorText::MissingLangBanner, i18n).to_string(),
        TranslatorStatus::Cancelled => pick(i18n, [
            "任务已取消", "工作已取消", "Task cancelled", "タスクをキャンセルしました",
            "작업이 취소되었습니다", "Aufgabe abgebrochen", "Tâche annulée", "Tarea cancelada",
            "Attività annullata", "Tarefa cancelada", "Задача отменена", "Zadanie anulowane",
            "Görev iptal edildi", "Đã hủy tác vụ", "Tugas dibatalkan", "تم إلغاء المهمة",
        ])
        .to_string(),
        TranslatorStatus::CancelRequested => pick(i18n, [
            "已请求取消当前任务", "已請求取消目前工作", "Cancelling active task...", "現在のタスクのキャンセルを要求しました",
            "현재 작업 취소 요청됨", "Aktive Aufgabe wird abgebrochen...", "Annulation de la tâche en cours...", "Cancelando tarea actual...",
            "Annullamento attività in corso...", "Cancelando tarefa ativa...", "Отмена текущей задачи...", "Anulowanie bieżącego zadania...",
            "Etkin görev iptal ediliyor...", "Đang yêu cầu hủy tác vụ...", "Membatalkan tugas aktif...", "جارٍ إلغاء المهمة الحالية...",
        ])
        .to_string(),
        TranslatorStatus::NeedSourceText => pick(i18n, [
            "请先输入待翻译文本", "請先輸入待翻譯文字", "Enter text to translate first", "翻訳するテキストを入力してください",
            "번역할 텍스트를 입력하세요", "Bitte zuerst Text eingeben", "Saisissez d'abord le texte à traduire", "Introduce primero el texto a traducir",
            "Inserisci prima il testo da tradurre", "Digite primeiro o texto para traduzir", "Сначала введите текст для перевода", "Najpierw wpisz tekst do przetłumaczenia",
            "Önce çevrilecek metni girin", "Nhập văn bản cần dịch trước", "Masukkan teks yang akan diterjemahkan", "أدخل النص المراد ترجمته أولاً",
        ])
        .to_string(),
        TranslatorStatus::NeedOnlineConsent => pick(i18n, [
            "已勾选在线引擎，请先开启「允许在线发送」", "已勾選線上引擎，請先開啟「允許線上傳送」", "Online engine selected — enable Allow Online first", "オンラインエンジン使用時は「オンライン送信を許可」を有効にしてください",
            "온라인 엔진이 선택되었습니다. 온라인 전송 허용을 켜세요", "Online-Engine gewählt — bitte Online erlauben aktivieren", "Moteur en ligne sélectionné — activez Autoriser en ligne", "Motor en línea seleccionado: activa Permitir en línea",
            "Motore online selezionato: abilita Consenti online", "Motor online selecionado: ative Permitir online", "Выбран онлайн-движок — включите разрешение онлайн", "Wybrano silnik online — włącz Zezwól online",
            "Çevrimiçi motor seçili — önce Çevrimiçine izin ver açın", "Đã chọn dịch trực tuyến — hãy bật Cho phép trực tuyến", "Mesin daring dipilih — aktifkan Izinkan daring dulu", "تم اختيار محرك عبر الإنترنت — فعّل السماح بالاتصال أولاً",
        ])
        .to_string(),
        TranslatorStatus::OfflineLocked => pick(i18n, [
            "已启用纯离线锁，禁止在线翻译，仅可使用本地词表", "已啟用純離線鎖，禁止線上翻譯，僅可使用本地詞表", "Pure offline mode is locked — only local glossary is allowed", "完全オフライン固定のためオンライン翻訳は使用できません",
            "순수 오프라인 잠금이 활성화되어 로컬 용어집만 사용할 수 있습니다", "Rein offline gesperrt — nur lokales Glossar erlaubt", "Mode hors ligne verrouillé — seul le glossaire local est autorisé", "Modo sin conexión bloqueado: solo se permite glosario local",
            "Modalità offline bloccata: consentito solo il glossario locale", "Modo offline bloqueado — apenas glossário local permitido", "Включён режим только офлайн — доступен только глоссарий", "Tryb offline zablokowany — dostępny tylko lokalny słownik",
            "Salt çevrimdışı kilitli — yalnızca yerel sözlük kullanılabilir", "Đã khóa thuần ngoại tuyến — chỉ cho phép từ điển cục bộ", "Kunci luring murni aktif — hanya glosarium lokal diizinkan", "وضع عدم الاتصال مقفل — يُسمح بالقاموس المحلي فقط",
        ])
        .to_string(),
        TranslatorStatus::NeedImagePath => pick(i18n, [
            "请输入有效的本机图像绝对路径", "請輸入有效的本機圖像絕對路徑", "Enter a valid local image path", "有効なローカル画像パスを入力してください",
            "유효한 로컬 이미지 경로를 입력하세요", "Gültigen lokalen Bildpfad eingeben", "Indiquez un chemin d'image local valide", "Indica una ruta de imagen local válida",
            "Inserisci un percorso immagine locale valido", "Informe um caminho de imagem local válido", "Укажите корректный путь к локальному изображению", "Podaj prawidłową lokalną ścieżkę obrazu",
            "Geçerli bir yerel görsel yolu girin", "Nhập đường dẫn ảnh cục bộ hợp lệ", "Masukkan jalur gambar lokal yang valid", "أدخل مسار صورة محلية صالحاً",
        ])
        .to_string(),
        TranslatorStatus::Copied => i18n.tr("clipboard.copiedToast", "Copied to clipboard"),
        TranslatorStatus::LangSettingsOpened => pick(i18n, [
            "已打开 Windows 语言设置", "已開啟 Windows 語言設定", "Opened Windows Language Settings", "Windows の言語設定を開きました",
            "Windows 언어 설정을 열었습니다", "Windows-Spracheinstellungen geöffnet", "Paramètres de langue Windows ouverts", "Ajustes de idioma de Windows abiertos",
            "Impostazioni lingua di Windows aperte", "Configurações de idioma do Windows abertas", "Открыты языковые настройки Windows", "Otwarto ustawienia języka Windows",
            "Windows Dil Ayarları açıldı", "Đã mở Cài đặt ngôn ngữ Windows", "Pengaturan Bahasa Windows dibuka", "تم فتح إعدادات اللغة في Windows",
        ])
        .to_string(),
        TranslatorStatus::LangSettingsFailed => pick(i18n, [
            "无法打开 Windows 语言设置", "無法開啟 Windows 語言設定", "Unable to open Windows Language Settings", "Windows の言語設定を開けませんでした",
            "Windows 언어 설정을 열 수 없습니다", "Windows-Spracheinstellungen konnten nicht geöffnet werden", "Impossible d'ouvrir les paramètres de langue", "No se pudieron abrir los ajustes de idioma",
            "Impossibile aprire le impostazioni lingua", "Não foi possível abrir as configurações de idioma", "Не удалось открыть настройки языка Windows", "Nie można otworzyć ustawień języka Windows",
            "Windows Dil Ayarları açılamadı", "Không thể mở Cài đặt ngôn ngữ Windows", "Gagal membuka Pengaturan Bahasa Windows", "تعذّر فتح إعدادات اللغة في Windows",
        ])
        .to_string(),
        TranslatorStatus::ServiceOffline => pick(i18n, [
            "后台服务未连接，无法执行翻译或识字", "背景服務未連線，無法執行翻譯或識字", "Background service unavailable — unable to run translation", "バックグラウンドサービス未接続のため実行できません",
            "백그라운드 서비스가 오프라인 상태입니다", "Hintergrunddienst nicht verbunden", "Service d'arrière-plan hors ligne", "Servicio en segundo plano sin conexión",
            "Servizio in background non connesso", "Serviço em segundo plano indisponível", "Фоновая служба недоступна", "Usługa w tle jest niedostępna",
            "Arka plan hizmeti çevrimdışı", "Dịch vụ nền đang ngoại tuyến", "Layanan latar belakang luring", "الخدمة الخلفية غير متصلة — تعذّر تنفيذ الترجمة",
        ])
        .to_string(),
        TranslatorStatus::HostBusy => pick(i18n, [
            "后台服务繁忙，请稍后重试", "背景服務忙碌，請稍後重試", "Background service is busy; try again", "サービスが混み合っています",
            "서비스가 사용 중입니다", "Dienst ausgelastet, bitte erneut versuchen", "Service occupé, veuillez réessayer", "Servicio ocupado, inténtalo de nuevo",
            "Servizio occupato, riprova", "Serviço ocupado, tente novamente", "Служба занята, повторите позже", "Usługa zajęta, spróbuj ponownie",
            "Hizmet meşgul, tekrar deneyin", "Dịch vụ đang bận, hãy thử lại", "Layanan sibuk, coba lagi", "الخدمة مشغولة، يرجى المحاولة لاحقاً",
        ])
        .to_string(),
        TranslatorStatus::ModuleDisabled => pick(i18n, [
            "翻译或 OCR 模块未启用", "翻譯或 OCR 模組未啟用", "OCR / Translation module is not enabled", "OCR・翻訳モジュールが無効です",
            "OCR / 번역 모듈이 비활성화되어 있습니다", "OCR-/Übersetzungsmodul ist nicht aktiviert", "Module OCR / Traduction non activé", "El módulo de OCR / Traducción no está activado",
            "Modulo OCR / Traduzione non attivo", "Módulo OCR / Tradução não ativado", "Модуль OCR / перевода не включён", "Moduł OCR / tłumaczenia nie jest włączony",
            "OCR / Çeviri modülü etkin değil", "Mô-đun OCR / Dịch chưa được bật", "Modul OCR / Terjemahan belum aktif", "وحدة الترجمة أو OCR غير مفعّلة",
        ])
        .to_string(),
        TranslatorStatus::InvalidRequest => pick(i18n, [
            "请求参数无效，请检查输入", "請求參數無效，請檢查輸入", "Invalid input; check your entry", "入力内容を確認してください",
            "입력값이 올바르지 않습니다", "Ungültige Eingabe, bitte prüfen", "Entrée invalide, vérifiez la saisie", "Entrada no válida",
            "Input non valido", "Entrada inválida", "Неверные данные", "Nieprawidłowe dane",
            "Geçersiz giriş", "Dữ liệu không hợp lệ", "Input tidak valid", "مدخلات غير صالحة",
        ])
        .to_string(),
        TranslatorStatus::Unsupported => pick(i18n, [
            "当前引擎暂不支持此操作", "目前引擎暫不支援此操作", "Action is not supported by this engine", "この操作はサポートされていません",
            "이 작업은 지원되지 않습니다", "Diese Aktion wird nicht unterstützt", "Action non prise en charge", "Acción no compatible",
            "Azione non supportata", "Ação não suportada", "Операция не поддерживается", "Operacja nieobsługiwana",
            "İşlem desteklenmiyor", "Thao tác không được hỗ trợ", "Tindakan tidak didukung", "هذا الإجراء غير مدعوم",
        ])
        .to_string(),
        TranslatorStatus::ActionFailed => pick(i18n, [
            "识别或翻译未能完成，请重试", "識字或翻譯未能完成，請重試", "Translation / OCR failed; please retry", "翻訳または OCR に失敗しました",
            "번역 또는 OCR 실행에 실패했습니다", "Übersetzung oder OCR fehlgeschlagen", "Échec de la traduction ou de l'OCR", "Error al traducir o reconocer",
            "Traduzione o OCR non riuscita", "Falha na tradução ou OCR", "Ошибка перевода или распознавания", "Błąd tłumaczenia lub OCR",
            "Çeviri veya OCR başarısız oldu", "Dịch hoặc OCR thất bại", "Terjemahan atau OCR gagal", "تعذّرت الترجمة أو التعرف على النص",
        ])
        .to_string(),
        TranslatorStatus::TimedOut => pick(i18n, [
            "等待翻译结果超时", "等待翻譯結果逾時", "Timed out waiting for translation result", "結果の待機がタイムアウトしました",
            "결과 대기 시간이 초과되었습니다", "Zeitüberschreitung beim Warten auf das Ergebnis", "Délai d'attente du résultat dépassé", "Tiempo de espera agotado",
            "Timeout attesa risultato", "Tempo limite de resultado esgotado", "Превышено время ожидания результата", "Przekroczono czas oczekiwania na wynik",
            "Sonuç bekleme süresi doldu", "Hết thời gian chờ kết quả", "Waktu tunggu hasil habis", "انتهت مهلة انتظار نتيجة الترجمة",
        ])
        .to_string(),
        TranslatorStatus::WatchFailed => pick(i18n, [
            "读取本地翻译结果失败", "讀取本地翻譯結果失敗", "Failed to read local translation result", "ローカル結果の読み込みに失敗しました",
            "로컬 결과를 읽지 못했습니다", "Lokales Ergebnis konnte nicht gelesen werden", "Impossible de lire le résultat local", "No se pudo leer el resultado local",
            "Impossibile leggere il risultato locale", "Falha ao ler o resultado local", "Не удалось прочитать локальный результат", "Nie udało się odczytać lokalnego wyniku",
            "Yerel sonuç okunamadı", "Không thể đọc kết quả cục bộ", "Gagal membaca hasil lokal", "تعذّرت قراءة نتيجة الترجمة المحلية",
        ])
        .to_string(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::i18n::LOCALE_SPECS;

    #[test]
    fn translator_i18n_covers_all_16_locales_without_debug_leaks() {
        for spec in LOCALE_SPECS {
            let cat = I18nCatalog::load(spec.code);
            let ready = format_status(&TranslatorStatus::ReadyOffline, &cat);
            let offline = format_status(&TranslatorStatus::ServiceOffline, &cat);
            let busy = text(TranslatorText::BusyResults, &cat);
            assert!(!ready.is_empty() && !offline.is_empty());
            assert!(!busy.contains("result.json"));
            assert!(!text(TranslatorText::RunOcr, &cat).contains("#12"));
            assert!(!text(TranslatorText::RunOverlay, &cat).contains("#13"));
            assert!(!text(TranslatorText::OverlayPreviewTitle, &cat).contains("translated.png"));
            if spec.code == "ar" {
                assert!(ready.chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)));
                assert!(offline.chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)));
                assert!(window_title(&cat).chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)));
            }
            for code in [
                "offline",
                "openai_key_required",
                "deepl_key_required",
                "key_invalid",
                "http_429",
                "glossary_miss",
                "network_unavailable",
            ] {
                let msg = friendly_engine_error(code, &cat);
                assert!(!msg.is_empty());
                assert!(!msg.contains(code), "raw code {code} leaked in {}", spec.code);
            }
        }
    }
}
