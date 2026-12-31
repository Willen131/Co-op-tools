// Purpose: 16-locale localization and clean user-facing copy for the OCR Workbench.
// Entry: text(), format_status(), OcrText, OcrStatus, window_title().
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/ocr_i18n.rs (NU03).
// Ownership: Self-contained 16-locale table with RTL Arabic support; zero raw error codes.
// Thread: Pure read-only lookup functions safe on any thread.
// Failure: Unknown locale codes fall back cleanly to English.

use std::io;

use crate::i18n::I18nCatalog;
use crate::kernel_ipc::KernelStatus;

#[derive(Debug, Clone, PartialEq, Eq)]
pub(super) enum OcrStatus {
    Ready,
    Scanning,
    Completed(String, usize),
    NoTextFound,
    MissingLanguage,
    Translating,
    Translated(String),
    OfflineLocked,
    MaxEnginesSelected,
    EngineError(String),
    OutboundCancelled,
    CopiedText,
    CopiedMarkdown,
    CopiedTable,
    CsvSaved,
    Pinned,
    Cancelled,
    NeedImagePath,
    NeedText,
    ServiceOffline,
    HostBusy,
    ModuleDisabled,
    InvalidRequest,
    ActionFailed,
    TimedOut,
    LangSettingsOpened,
    LangSettingsFailed,
}

impl OcrStatus {
    pub(super) fn is_ok(&self) -> bool {
        matches!(
            self,
            Self::Ready
                | Self::Scanning
                | Self::Completed(_, _)
                | Self::NoTextFound
                | Self::Translating
                | Self::Translated(_)
                | Self::OutboundCancelled
                | Self::CopiedText
                | Self::CopiedMarkdown
                | Self::CopiedTable
                | Self::CsvSaved
                | Self::Pinned
                | Self::Cancelled
                | Self::LangSettingsOpened
        )
    }

    pub(super) fn from_kernel_status(status: KernelStatus) -> Self {
        match status {
            KernelStatus::Busy => Self::HostBusy,
            KernelStatus::NotRegistered => Self::ModuleDisabled,
            KernelStatus::InvalidArgument => Self::InvalidRequest,
            _ => Self::ActionFailed,
        }
    }

    pub(super) fn from_io_error(err: &io::Error) -> Self {
        match err.kind() {
            io::ErrorKind::Interrupted => Self::Cancelled,
            io::ErrorKind::TimedOut => Self::TimedOut,
            _ => Self::ActionFailed,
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
pub(super) enum OcrText {
    WindowTitle,
    TabText,
    TabMarkdown,
    TabTranslate,
    ChooseImage,
    Language,
    Engine,
    ModelTier,
    TierSmall,
    TierMedium,
    CopyTableRich,
    TableCopyGuide,
    ImagePromptTitle,
    PreviewFailed,
    ImagePromptHint,
    PathPlaceholder,
    RunRecognize,
    Rescan,
    CopyText,
    CopyMarkdown,
    SendToTranslate,
    NoTextTitle,
    NoTextHint,
    ScanningBadge,
    EditableHint,
    MarkdownEmpty,
    OfflineLockBadge,
    OfflineLockHint,
    ConfirmOutboundTitle,
    ConfirmOutboundBody,
    ConfirmOutboundSend,
    ProviderLabel,
    TargetLangLabel,
    PreviewLabel,
    OverlayTranslate,
    HighlightCount,
    GlossaryPlaceholder,
}

pub(super) fn window_title(i18n: &I18nCatalog) -> String {
    text(OcrText::WindowTitle, i18n).to_string()
}

pub(super) fn glossary_placeholder(i18n: &I18nCatalog) -> &'static str {
    text(OcrText::GlossaryPlaceholder, i18n)
}

pub(super) fn text(key: OcrText, i18n: &I18nCatalog) -> &'static str {
    match key {
        OcrText::WindowTitle => pick(i18n, [
            "Co-op Tools · 识字工作台", "Co-op Tools · 識字工作台", "Co-op Tools · OCR Workbench", "Co-op Tools · OCR ワークベンチ",
            "Co-op Tools · OCR 워크벤치", "Co-op Tools · OCR-Werkbank", "Co-op Tools · Atelier OCR", "Co-op Tools · Mesa OCR",
            "Co-op Tools · Area OCR", "Co-op Tools · Bancada OCR", "Co-op Tools · OCR Студия", "Co-op Tools · Panel OCR",
            "Co-op Tools · OCR Alanı", "Co-op Tools · Bàn OCR", "Co-op Tools · Meja OCR", "Co-op Tools · مساحة OCR",
        ]),
        OcrText::TabText => pick(i18n, [
            "识别原文", "識別原文", "Text", "認識テキスト",
            "인식 원문", "Text", "Texte", "Texto",
            "Testo", "Texto", "Текст", "Tekst",
            "Metin", "Văn bản", "Teks", "النص",
        ]),
        OcrText::TabMarkdown => pick(i18n, [
            "表格 Markdown", "表格 Markdown", "Table Markdown", "表 Markdown",
            "표 Markdown", "Tabelle Markdown", "Tableau Markdown", "Tabla Markdown",
            "Tabella Markdown", "Tabela Markdown", "Таблица Markdown", "Tabela Markdown",
            "Tablo Markdown", "Bảng Markdown", "Tabel Markdown", "جدول Markdown",
        ]),
        OcrText::TabTranslate => pick(i18n, [
            "多引擎翻译", "多引擎翻譯", "Translate", "マルチ翻訳",
            "다중 번역", "Übersetzen", "Traduire", "Traducir",
            "Traduci", "Traduzir", "Перевод", "Tłumacz",
            "Çeviri", "Dịch", "Terjemah", "ترجمة",
        ]),
        OcrText::ChooseImage => pick(i18n, [
            "选择图片", "選擇圖片", "Choose image", "画像を選択",
            "이미지 선택", "Bild auswählen", "Choisir une image", "Elegir imagen",
            "Scegli immagine", "Escolher imagem", "Выбрать изображение", "Wybierz obraz",
            "Görsel seç", "Chọn ảnh", "Pilih gambar", "اختر صورة",
        ]),
        OcrText::Language => pick(i18n, [
            "语言", "語言", "Language", "言語", "언어", "Sprache", "Langue", "Idioma",
            "Lingua", "Idioma", "Язык", "Język", "Dil", "Ngôn ngữ", "Bahasa", "اللغة",
        ]),
        OcrText::Engine => pick(i18n, [
            "引擎", "引擎", "Engine", "エンジン", "엔진", "Engine", "Moteur", "Motor",
            "Motore", "Motor", "Движок", "Silnik", "Motor", "Bộ máy", "Mesin", "المحرك",
        ]),
        OcrText::ModelTier => pick(i18n, [
            "精度", "精度", "Tier", "精度", "정밀도", "Stufe", "Niveau", "Nivel",
            "Livello", "Nível", "Точность", "Poziom", "Seviye", "Mức", "Tingkat", "الدقة",
        ]),
        OcrText::TierSmall => pick(i18n, [
            "精简", "精簡", "Small", "軽量", "경량", "Klein", "Léger", "Ligero",
            "Leggero", "Leve", "Лёгкая", "Lekki", "Hafif", "Nhẹ", "Ringan", "سريع",
        ]),
        OcrText::TierMedium => pick(i18n, [
            "高精度", "高精度", "Medium", "高精度", "고정밀", "Präzise", "Précis", "Preciso",
            "Preciso", "Preciso", "Точная", "Dokładny", "Hassas", "Chính xác", "Akurat", "دقيق",
        ]),
        OcrText::CopyTableRich => pick(i18n, [
            "复制表格 (Excel/Word)", "複製表格 (Excel/Word)", "Copy Table (Excel/Word)", "表コピー (Excel/Word)",
            "표 복사 (Excel/Word)", "Tabelle (Excel/Word)", "Copier tableau (Excel/Word)", "Copiar tabla (Excel/Word)",
            "Copia tabella (Excel/Word)", "Copiar tabela (Excel/Word)", "Копировать таблицу (Excel/Word)", "Kopiuj tabelę (Excel/Word)",
            "Tablo kopyala (Excel/Word)", "Chép bảng (Excel/Word)", "Salin Tabel (Excel/Word)", "نسخ الجدول (Excel/Word)",
        ]),
        OcrText::TableCopyGuide => pick(i18n, [
            "复制 Markdown 适合笔记与文档；复制表格含 HTML+TSV，可直接粘贴到 Excel / Word",
            "複製 Markdown 適合筆記與文件；複製表格含 HTML+TSV，可直接貼上到 Excel / Word",
            "Copy Markdown for docs & notes · Copy Table (HTML+TSV) pastes directly into Excel / Word",
            "Markdown コピーはメモ向け · 表コピー（HTML+TSV）は Excel / Word にそのまま貼付可能",
            "Markdown 복사는 문서용 · 표 복사(HTML+TSV)는 Excel / Word에 바로 붙여넣기 가능",
            "Markdown für Notizen · Tabelle kopieren (HTML+TSV) direkt für Excel / Word",
            "Markdown pour vos notes · Copier tableau (HTML+TSV) à coller dans Excel / Word",
            "Markdown para notas · Copiar tabla (HTML+TSV) se pega directo en Excel / Word",
            "Markdown per note · Copia tabella (HTML+TSV) si incolla direttamente in Excel / Word",
            "Markdown para notas · Copiar tabela (HTML+TSV) cola direto no Excel / Word",
            "Markdown — для заметок · Копировать таблицу (HTML+TSV) — для вставки в Excel / Word",
            "Markdown do notatek · Kopiuj tabelę (HTML+TSV) do wklejenia w Excel / Word",
            "Notlar için Markdown · Tablo kopyala (HTML+TSV) doğrudan Excel / Word'e yapışır",
            "Markdown cho ghi chú · Chép bảng (HTML+TSV) dán trực tiếp vào Excel / Word",
            "Markdown untuk catatan · Salin Tabel (HTML+TSV) langsung tempel ke Excel / Word",
            "نسخ Markdown للملاحظات · نسخ الجدول (HTML+TSV) يُلصق مباشرة في Excel وWord",
        ]),
        OcrText::PreviewFailed => pick(i18n, [
            "无法预览图片", "無法預覽圖片", "Image preview unavailable", "画像をプレビューできません",
            "이미지를 미리 볼 수 없습니다", "Keine Bildvorschau verfügbar", "Aperçu indisponible", "Vista previa no disponible",
            "Anteprima non disponibile", "Prévia indisponível", "Предпросмотр недоступен", "Podgląd niedostępny",
            "Önizleme kullanılamıyor", "Không thể xem trước ảnh", "Pratinjau tidak tersedia", "معاينة الصورة غير متاحة",
        ]),
        OcrText::ImagePromptTitle => pick(i18n, [
            "选择或输入图片路径开始离线识字", "選擇或輸入圖片路徑開始離線識字", "Choose or enter an image path for offline OCR", "画像パスを入力してオフライン OCR を開始",
            "오프라인 OCR을 위해 이미지 경로를 입력하세요", "Bildpfad für Offline-OCR eingeben", "Indiquez une image pour l'OCR hors ligne", "Indica una imagen para OCR sin conexión",
            "Inserisci un'immagine per OCR offline", "Informe uma imagem para OCR offline", "Укажите изображение для офлайн OCR", "Podaj obraz do OCR offline",
            "Çevrimdışı OCR için görsel yolu girin", "Nhập đường dẫn ảnh để OCR ngoại tuyến", "Masukkan jalur gambar untuk OCR luring", "أدخل مسار صورة للتعرف على النص دون اتصال",
        ]),
        OcrText::ImagePromptHint => pick(i18n, [
            "支持 PNG / JPG / BMP / WebP，本地识别不上传图像", "支援 PNG / JPG / BMP / WebP，本地識別不上傳圖像", "Supports PNG / JPG / BMP / WebP · Runs locally without uploading", "PNG / JPG / BMP / WebP 対応・ローカル実行で画像送信なし",
            "PNG / JPG / BMP / WebP 지원 · 로컬 처리", "PNG / JPG / BMP / WebP · Lokal ohne Upload", "PNG / JPG / BMP / WebP · Traitement local uniquement", "PNG / JPG / BMP / WebP · Solo procesamiento local",
            "PNG / JPG / BMP / WebP · Solo elaborazione locale", "PNG / JPG / BMP / WebP · Processamento local", "PNG / JPG / BMP / WebP · Только локально", "PNG / JPG / BMP / WebP · Tylko lokalnie",
            "PNG / JPG / BMP / WebP · Yalnızca yerel", "Hỗ trợ PNG / JPG / BMP / WebP · Xử lý cục bộ", "Mendukung PNG / JPG / BMP / WebP · Lokal tanpa unggah", "يدعم PNG / JPG / BMP / WebP · يعمل محلياً دون رفع",
        ]),
        OcrText::PathPlaceholder => pick(i18n, [
            "输入本机图片路径", "輸入本機圖片路徑", "Local image path", "画像のパス",
            "이미지 경로", "Bildpfad", "Chemin de l’image", "Ruta de imagen",
            "Percorso immagine", "Caminho da imagem", "Путь к изображению", "Ścieżka obrazu",
            "Görsel yolu", "Đường dẫn ảnh", "Jalur gambar", "مسار الصورة",
        ]),
        OcrText::RunRecognize => pick(i18n, [
            "开始识别", "開始識別", "Scan", "認識開始",
            "인식", "Scannen", "Scanner", "Escanear",
            "Scansiona", "Escanear", "Распознать", "Skanuj",
            "Tara", "Quét", "Pindai", "مسح",
        ]),
        OcrText::Rescan => pick(i18n, [
            "重新识别", "重新識別", "Rescan", "再認識",
            "다시 인식", "Neu scannen", "Rescanner", "Reescanear",
            "Riscansiona", "Reescanear", "Повторить", "Skanuj ponownie",
            "Tekrar tara", "Quét lại", "Pindai ulang", "إعادة المسح",
        ]),
        OcrText::CopyText => pick(i18n, [
            "复制原文", "複製原文", "Copy Text", "テキストをコピー",
            "원문 복사", "Text kopieren", "Copier le texte", "Copiar texto",
            "Copia testo", "Copiar texto", "Копировать текст", "Kopiuj tekst",
            "Metni kopyala", "Sao chép văn bản", "Salin Teks", "نسخ النص",
        ]),
        OcrText::CopyMarkdown => pick(i18n, [
            "复制表格 MD", "複製表格 MD", "Copy Markdown", "表 MD をコピー",
            "표 MD 복사", "Markdown kopieren", "Copier Markdown", "Copiar Markdown",
            "Copia Markdown", "Copiar Markdown", "Копировать MD", "Kopiuj Markdown",
            "Markdown kopyala", "Sao chép Markdown", "Salin Markdown", "نسخ Markdown",
        ]),
        OcrText::SendToTranslate => pick(i18n, [
            "翻译文本", "翻譯文字", "Translate", "翻訳へ",
            "번역", "Übersetzen", "Traduire", "Traducir",
            "Traduci", "Traduzir", "Перевести", "Przetłumacz",
            "Çevir", "Dịch", "Terjemahkan", "ترجمة",
        ]),
        OcrText::NoTextTitle => pick(i18n, [
            "未检测到可识别文字", "未偵測到可識別文字", "No readable text detected", "認識できる文字が見つかりませんでした",
            "인식할 수 있는 텍스트가 없습니다", "Kein lesbarer Text erkannt", "Aucun texte lisible détecté", "No se detectó texto legible",
            "Nessun testo leggibile rilevato", "Nenhum texto legível detectado", "Читаемый текст не обнаружен", "Nie wykryto czytelnego tekstu",
            "Okunabilir metin algılanmadı", "Không phát hiện văn bản đọc được", "Tidak ada teks terbaca terdeteksi", "لم يتم العثور على نص قابل للقراءة",
        ]),
        OcrText::NoTextHint => pick(i18n, [
            "可尝试切换识别语种、提高截图清晰度，或更换图片后重新识别", "可嘗試切換識別語種、提高截圖清晰度，或更換圖片後重新識別", "Try switching OCR language, using a clearer crop, or rescanning another image", "言語切替や鮮明な画像での再認識をお試しください",
            "인식 언어를 변경하거나 더 선명한 이미지로 다시 시도해 보세요", "Wechsle die Sprache oder nutze einen schärferen Bildausschnitt", "Essayez une autre langue ou une capture plus nette", "Prueba otro idioma o una captura más nítida",
            "Prova a cambiare lingua o a usare uno screenshot più nitido", "Tente mudar o idioma ou usar uma imagem mais nítida", "Попробуйте сменить язык или использовать более чёткий снимок", "Spróbuj zmienić język lub użyć wyraźniejszego zrzutu",
            "Dili değiştirmeyi veya daha net bir görüntü denemeyi seçin", "Hãy thử đổi ngôn ngữ nhận dạng hoặc chọn ảnh rõ nét hơn", "Coba ganti bahasa OCR atau gunakan gambar yang lebih jelas", "جرّب تغيير اللغة أو استخدام لقطة أكثر وضوحاً",
        ]),
        OcrText::ScanningBadge => pick(i18n, [
            "正在离线识别文字…", "正在離線識別文字…", "Scanning text offline…", "オフライン認識中…",
            "오프라인 인식 중…", "Offline-OCR läuft…", "Analyse hors ligne…", "Escaneando sin conexión…",
            "Scansione offline…", "Reconhecendo offline…", "Офлайн-распознавание…", "Skanowanie offline…",
            "Çevrimdışı taranıyor…", "Đang quét ngoại tuyến…", "Memindai luring…", "جارٍ المسح دون اتصال…",
        ]),
        OcrText::EditableHint => pick(i18n, [
            "识别结果可直接编辑，点击左侧高亮框可联动定位", "識別結果可直接編輯，點擊左側高亮框可聯動定位", "Editable recognized text · Click boxes on the image to highlight", "認識結果は直接編集可能・左の枠クリックで強調表示",
            "인식 결과를 직접 편집하고 왼쪽 박스로 강조 표시할 수 있습니다", "Bearbeitbarer Text · Rahmen links zum Hervorheben klicken", "Texte modifiable · Cliquez sur les cadres pour surligner", "Texto editable · Haz clic en los recuadros para resaltar",
            "Testo modificabile · Fai clic sui riquadri per evidenziare", "Texto editável · Clique nas caixas para destacar", "Текст можно редактировать · Нажмите на рамки слева", "Tekst edytowalny · Kliknij ramki po lewej",
            "Düzenlenebilir metin · Vurgulamak için sol kutulara tıklayın", "Có thể sửa trực tiếp · Bấm khung bên trái để nổi bật", "Teks dapat diedit · Klik kotak gambar untuk sorot", "نص قابل للتعديل · انقر على المربعات للتمييز",
        ]),
        OcrText::MarkdownEmpty => pick(i18n, [
            "当前图片未识别到表格结构，可在此直接编辑 Markdown", "目前圖片未識別到表格結構，可在此直接編輯 Markdown", "No table structure detected yet · You can still edit Markdown here", "表構造は未検出です（ここで Markdown を編集できます）",
            "표 구조가 감지되지 않았습니다", "Keine Tabellenstruktur erkannt", "Aucune structure de tableau détectée", "No se detectó estructura de tabla",
            "Nessuna struttura tabellare rilevata", "Nenhuma estrutura de tabela detectada", "Структура таблицы не обнаружена", "Nie wykryto struktury tabeli",
            "Tablo yapısı algılanmadı", "Chưa phát hiện cấu trúc bảng", "Struktur tabel belum terdeteksi", "لم يتم اكتشاف بنية جدول",
        ]),
        OcrText::OfflineLockBadge => pick(i18n, [
            "纯离线已锁定", "純離線已鎖定", "Pure Offline Locked", "完全オフライン固定",
            "순수 오프라인 잠금", "Rein offline gesperrt", "Hors ligne verrouillé", "Sin conexión bloqueado",
            "Solo offline bloccato", "Offline puro bloqueado", "Только офлайн", "Tryb offline zablokowany",
            "Salt çevrimdışı kilitli", "Khóa thuần ngoại tuyến", "Kunci luring murni", "مقفل دون اتصال",
        ]),
        OcrText::OfflineLockHint => pick(i18n, [
            "已启用纯离线锁，在线翻译已禁用，仅允许本地词表", "已啟用純離線鎖，線上翻譯已停用，僅允許本地詞表", "Pure offline mode is locked — online engines are disabled", "完全オフライン設定のためオンライン翻訳は無効です",
            "순수 오프라인이 잠겨 있어 온라인 번역이 차단됩니다", "Online-Dienste sind durch den Offline-Modus gesperrt", "Les moteurs en ligne sont bloqués par le mode hors ligne", "Los motores en línea están bloqueados en modo sin conexión",
            "I motori online sono bloccati dalla modalità offline", "Motores online bloqueados pelo modo offline puro", "Онлайн-движки заблокированы режимом офлайн", "Silniki online są zablokowane w trybie offline",
            "Salt çevrimdışı kilidi nedeniyle çevrimiçi motorlar kapalı", "Chế độ ngoại tuyến đang khóa các bộ dịch trực tuyến", "Mesin daring dinonaktifkan oleh kunci luring murni", "المحركات عبر الإنترنت معطلة بسبب قفل عدم الاتصال",
        ]),
        OcrText::ConfirmOutboundTitle => pick(i18n, [
            "确认发送到在线翻译服务", "確認傳送到線上翻譯服務", "Confirm Online Translation", "オンライン翻訳への送信確認",
            "온라인 번역 전송 확인", "Online-Versand bestätigen", "Confirmer l'envoi en ligne", "Confirmar envío en línea",
            "Conferma invio online", "Confirmar envio online", "Подтвердить отправку онлайн", "Potwierdź wysłanie online",
            "Çevrimiçi gönderimi onayla", "Xác nhận gửi dịch trực tuyến", "Konfirmasi Kirim Daring", "تأكيد الإرسال للترجمة عبر الإنترنت",
        ]),
        OcrText::ConfirmOutboundBody => pick(i18n, [
            "即将把以下文本发送至所选第三方翻译服务，默认取消，仅在您明确确认后发送。", "即將把以下文字傳送至所選第三方翻譯服務，預設取消，僅在您明確確認後傳送。", "The text below will be sent to the selected online provider(s). Cancelled by default unless you explicitly confirm.", "以下のテキストを選択したオンライン翻訳へ送信します。既定はキャンセルです。",
            "아래 텍스트를 선택한 온라인 번역 서비스로 전송합니다. 기본값은 취소입니다.", "Der folgende Text wird an den gewählten Dienst gesendet. Standardmäßig abgebrochen.", "Le texte ci-dessous sera envoyé au service choisi. Annulé par défaut.", "El texto se enviará al servicio elegido. Cancelado por defecto.",
            "Il testo seguente verrà inviato al servizio scelto. Annullato per impostazione predefinita.", "O texto abaixo será enviado ao serviço escolhido. Cancelado por padrão.", "Текст ниже будет отправлен выбранному сервису. По умолчанию отмена.", "Poniższy tekst zostanie wysłany do wybranej usługi. Domyślnie anuluj.",
            "Aşağıdaki metin seçili hizmete gönderilecektir. Varsayılan iptaldir.", "Văn bản dưới đây sẽ được gửi tới dịch vụ đã chọn. Mặc định hủy.", "Teks di bawah akan dikirim ke layanan terpilih. Bawaan batal.", "سيتم إرسال النص أدناه إلى الخدمة المختارة. الإلغاء هو الخيار الافتراضي.",
        ]),
        OcrText::ConfirmOutboundSend => pick(i18n, [
            "确认发送", "確認傳送", "Send Online", "送信する",
            "전송 확인", "Jetzt senden", "Envoyer", "Enviar",
            "Invia", "Enviar", "Отправить", "Wyślij",
            "Gönder", "Gửi ngay", "Kirim", "إرسال الآن",
        ]),
        OcrText::ProviderLabel => pick(i18n, [
            "服务", "服務", "Providers", "サービス",
            "서비스", "Dienste", "Services", "Servicios",
            "Servizi", "Serviços", "Сервисы", "Usługi",
            "Hizmetler", "Dịch vụ", "Layanan", "الخدمات",
        ]),
        OcrText::TargetLangLabel => pick(i18n, [
            "目标语种", "目標語種", "Target", "翻訳先",
            "대상 언어", "Ziel", "Cible", "Destino",
            "Destinazione", "Destino", "Язык", "Język",
            "Hedef", "Đích", "Target", "الهدف",
        ]),
        OcrText::PreviewLabel => pick(i18n, [
            "发送内容预览", "傳送內容預覽", "Text Preview", "送信内容",
            "전송 미리보기", "Vorschau", "Aperçu", "Vista previa",
            "Anteprima", "Prévia", "Предпросмотр", "Podgląd",
            "Önizleme", "Xem trước", "Pratinjau", "معاينة",
        ]),
        OcrText::OverlayTranslate => pick(i18n, [
            "原位译图", "原位譯圖", "Overlay Translate", "画像内翻訳",
            "이미지 번역", "Bildübersetzung", "Traduire l'image", "Traducir imagen",
            "Traduci immagine", "Traduzir imagem", "Перевод на фото", "Tłumacz obraz",
            "Görsel çeviri", "Dịch trên ảnh", "Terjemah gambar", "ترجمة الصورة",
        ]),
        OcrText::HighlightCount => pick(i18n, [
            "识别块", "識別區塊", "blocks", "ブロック",
            "블록", "Blöcke", "blocs", "bloques",
            "blocchi", "blocos", "блоков", "bloki",
            "blok", "khối", "blok", "كتل",
        ]),
        OcrText::GlossaryPlaceholder => pick(i18n, [
            "术语表 · 原文=译文", "術語表 · 原文=譯文", "Glossary · source=target", "用語集 · 原文=訳文",
            "용어집 · 원문=번역", "Glossar · Quelle=Ziel", "Glossaire · source=cible", "Glosario · origen=destino",
            "Glossario · origine=destinazione", "Glossário · origem=destino", "Глоссарий · оригинал=перевод", "Słownik · źródło=cel",
            "Sözlük · kaynak=hedef", "Bảng thuật ngữ · gốc=đích", "Glosarium · sumber=target", "المسرد · الأصل=الترجمة",
        ]),
    }
}

pub(super) fn engine_label(raw: &str, i18n: &I18nCatalog) -> String {
    match raw.trim().to_ascii_lowercase().as_str() {
        "small" => text(OcrText::TierSmall, i18n).to_string(),
        "medium" => text(OcrText::TierMedium, i18n).to_string(),
        "glossary" | "web" | "index_translate" | "google" | "deepl" | "openai"
        | "directml" | "cpu" | "windows" => {
            crate::views::translator::i18n_local::engine_display_name(raw, i18n)
        }
        _ => pick(i18n, [
            "自动", "自動", "Auto", "自動",
            "자동", "Auto", "Auto", "Auto",
            "Auto", "Auto", "Авто", "Auto",
            "Otomatik", "Tự động", "Otomatis", "تلقائي",
        ]).to_string(),
    }
}

pub(super) fn format_status(status: &OcrStatus, i18n: &I18nCatalog) -> String {
    match status {
        OcrStatus::Ready => text(OcrText::ImagePromptHint, i18n).to_string(),
        OcrStatus::CopiedTable => pick(i18n, [
            "已复制表格", "已複製表格", "Table copied", "表をコピーしました",
            "표 복사됨", "Tabelle kopiert", "Tableau copié", "Tabla copiada",
            "Tabella copiata", "Tabela copiada", "Таблица скопирована", "Skopiowano tabelę",
            "Tablo kopyalandı", "Đã sao chép bảng", "Tabel disalin", "تم نسخ الجدول",
        ]).into(),
        OcrStatus::CsvSaved => pick(i18n, [
            "已导出 CSV", "已匯出 CSV", "CSV exported", "CSV を書き出しました",
            "CSV 내보냄", "CSV exportiert", "CSV exporté", "CSV exportado",
            "CSV esportato", "CSV exportado", "CSV экспортирован", "Wyeksportowano CSV",
            "CSV dışa aktarıldı", "Đã xuất CSV", "CSV diekspor", "تم تصدير CSV",
        ]).into(),
        OcrStatus::Pinned => pick(i18n, [
            "已贴出译图", "已貼出譯圖", "Translation pinned", "翻訳画像をピン留めしました",
            "번역 이미지 고정됨", "Übersetzung angeheftet", "Traduction épinglée", "Traducción fijada",
            "Traduzione fissata", "Tradução fixada", "Перевод закреплён", "Przypięto tłumaczenie",
            "Çeviri sabitlendi", "Đã ghim ảnh dịch", "Terjemahan disematkan", "تم تثبيت صورة الترجمة",
        ]).into(),
        OcrStatus::Scanning => text(OcrText::ScanningBadge, i18n).to_string(),
        OcrStatus::Completed(engine, count) => format!(
            "{} · {} {}",
            engine_label(engine, i18n),
            count,
            text(OcrText::HighlightCount, i18n)
        ),
        OcrStatus::NoTextFound => text(OcrText::NoTextTitle, i18n).to_string(),
        OcrStatus::MissingLanguage => pick(i18n, [
            "缺少系统 OCR 语言包，请在 Windows 语言设置中安装", "缺少系統 OCR 語言套件，請在 Windows 語言設定中安裝",
            "Windows OCR language pack missing; install in Language Settings", "Windows OCR 言語パックが不足しています",
            "Windows OCR 언어 팩이 필요합니다", "Windows-OCR-Sprachpaket fehlt",
            "Pack de langue OCR Windows manquant", "Falta el paquete OCR de Windows",
            "Pacchetto lingua OCR mancante", "Pacote OCR do Windows ausente",
            "Отсутствует языковой пакет Windows OCR", "Brak pakietu językowego Windows OCR",
            "Windows OCR dil paketi eksik", "Thiếu gói ngôn ngữ Windows OCR",
            "Paket bahasa Windows OCR tidak ada", "حزمة لغة Windows OCR مفقودة",
        ]).to_string(),
        OcrStatus::Translating => pick(i18n, [
            "正在多引擎并发翻译…", "正在多引擎並行翻譯…", "Translating across engines…", "マルチエンジン翻訳中…",
            "다중 엔진 번역 중…", "Übersetze parallel…", "Traduction multi-moteurs…", "Traduciendo en paralelo…",
            "Traduzione multi-motore…", "Traduzindo em paralelo…", "Параллельный перевод…", "Tłumaczenie wielosilnikowe…",
            "Çoklu motorla çevriliyor…", "Đang dịch đa bộ máy…", "Menerjemahkan paralel…", "جارٍ الترجمة بمحركات متعددة…",
        ]).to_string(),
        OcrStatus::Translated(engine) => format!("{} · {}", text(OcrText::TabTranslate, i18n), engine_label(engine, i18n)),
        OcrStatus::OfflineLocked => text(OcrText::OfflineLockHint, i18n).to_string(),
        OcrStatus::MaxEnginesSelected => pick(i18n, [
            "单次最多同时启用 4 个翻译引擎", "單次最多同時啟用 4 個翻譯引擎", "Select up to 4 translation engines at once", "同時に選択できるエンジンは最大 4 つです",
            "한 번에 최대 4개의 엔진을 선택할 수 있습니다", "Maximal 4 Engines gleichzeitig wählbar", "4 moteurs maximum à la fois", "Máximo 4 motores a la vez",
            "Massimo 4 motori alla volta", "Máximo de 4 motores por vez", "Можно выбрать до 4 движков одновременно", "Maksymalnie 4 silniki naraz",
            "En fazla 4 motor aynı anda seçilebilir", "Chọn tối đa 4 bộ dịch cùng lúc", "Maksimal 4 mesin sekaligus", "يمكن اختيار 4 محركات كحد أقصى",
        ]).to_string(),
        OcrStatus::EngineError(code) => {
            crate::views::translator::i18n_local::friendly_engine_error(code, i18n).to_string()
        }
        OcrStatus::OutboundCancelled => pick(i18n, [
            "已取消在线发送，文本未离开本机", "已取消線上傳送，文字未離開本機", "Online send cancelled — text stayed local",
            "オンライン送信をキャンセルしました", "온라인 전송이 취소되었습니다", "Online-Versand abgebrochen",
            "Envoi en ligne annulé", "Envío en línea cancelado", "Invio online annullato", "Envio online cancelado",
            "Отправка онлайн отменена", "Wysyłanie online anulowane", "Çevrimiçi gönderim iptal edildi",
            "Đã hủy gửi trực tuyến", "Pengiriman daring dibatalkan", "تم إلغاء الإرسال عبر الإنترنت",
        ]).to_string(),
        OcrStatus::CopiedText => i18n.tr("clipboard.copiedToast", "已复制原文"),
        OcrStatus::CopiedMarkdown => pick(i18n, [
            "已复制表格 Markdown", "已複製表格 Markdown", "Copied Markdown table", "表 Markdown をコピーしました",
            "표 Markdown 복사됨", "Markdown-Tabelle kopiert", "Tableau Markdown copié", "Tabla Markdown copiada",
            "Tabella Markdown copiata", "Tabela Markdown copiada", "Таблица Markdown скопирована", "Skopiowano tabelę Markdown",
            "Markdown tablosu kopyalandı", "Đã sao chép bảng Markdown", "Tabel Markdown disalin", "تم نسخ جدول Markdown",
        ]).to_string(),
        OcrStatus::Cancelled => pick(i18n, [
            "已取消当前任务", "已取消目前工作", "Task cancelled", "キャンセルしました",
            "작업 취소됨", "Abgebrochen", "Tâche annulée", "Tarea cancelada",
            "Annullato", "Cancelado", "Отменено", "Anulowano",
            "İptal edildi", "Đã hủy", "Dibatalkan", "تم الإلغاء",
        ]).to_string(),
        OcrStatus::NeedImagePath => text(OcrText::PathPlaceholder, i18n).to_string(),
        OcrStatus::NeedText => text(OcrText::NoTextTitle, i18n).to_string(),
        OcrStatus::ServiceOffline => pick(i18n, [
            "后台识字服务未连接", "背景識字服務未連線", "Background OCR service unavailable", "OCR サービス未接続",
            "OCR 서비스 오프라인", "OCR-Dienst nicht verbunden", "Service OCR hors ligne", "Servicio OCR sin conexión",
            "Servizio OCR offline", "Serviço OCR indisponível", "Служба OCR недоступна", "Usługa OCR niedostępna",
            "OCR hizmeti çevrimdışı", "Dịch vụ OCR ngoại tuyến", "Layanan OCR luring", "خدمة OCR غير متصلة",
        ]).to_string(),
        OcrStatus::HostBusy => pick(i18n, [
            "识字服务正忙，请稍候", "識字服務忙碌中，請稍候", "OCR service is busy", "OCR サービスが混み合っています",
            "OCR 서비스 사용 중", "OCR-Dienst ausgelastet", "Service OCR occupé", "Servicio OCR ocupado",
            "Servizio OCR occupato", "Serviço OCR ocupado", "Служба OCR занята", "Usługa OCR zajęta",
            "OCR hizmeti meşgul", "Dịch vụ OCR đang bận", "Layanan OCR sibuk", "خدمة OCR مشغولة",
        ]).to_string(),
        OcrStatus::ModuleDisabled => pick(i18n, [
            "识字模块未启用", "識字模組未啟用", "OCR module is not enabled", "OCR モジュール無効",
            "OCR 모듈 비활성화됨", "OCR-Modul deaktiviert", "Module OCR désactivé", "Módulo OCR desactivado",
            "Modulo OCR disattivato", "Módulo OCR desativado", "Модуль OCR отключён", "Moduł OCR wyłączony",
            "OCR modülü kapalı", "Mô-đun OCR chưa bật", "Modul OCR nonaktif", "وحدة OCR غير مفعّلة",
        ]).to_string(),
        OcrStatus::InvalidRequest => pick(i18n, [
            "路径或选项无效，请检查后重试", "路徑或選項無效，請檢查後重試", "Invalid path or option", "パスまたは設定が無効です",
            "경로 또는 옵션이 올바르지 않습니다", "Ungültiger Pfad oder Option", "Chemin ou option invalide", "Ruta u opción no válida",
            "Percorso o opzione non validi", "Caminho ou opção inválidos", "Неверный путь или параметр", "Nieprawidłowa ścieżka lub opcja",
            "Geçersiz yol veya seçenek", "Đường dẫn hoặc tùy chọn không hợp lệ", "Jalur atau opsi tidak valid", "مسار أو خيار غير صالح",
        ]).to_string(),
        OcrStatus::ActionFailed => pick(i18n, [
            "识别或翻译未能完成，请重试", "識別或翻譯未能完成，請重試", "OCR or translation did not complete", "認識または翻訳に失敗しました",
            "인식 또는 번역을 완료하지 못했습니다", "OCR oder Übersetzung fehlgeschlagen", "Échec de l'OCR ou de la traduction", "Error de OCR o traducción",
            "OCR o traduzione non riuscita", "Falha no OCR ou tradução", "Ошибка OCR или перевода", "Błąd OCR lub tłumaczenia",
            "OCR veya çeviri tamamlanamadı", "OCR hoặc dịch chưa hoàn tất", "OCR atau terjemahan gagal", "لم يكتمل التعرف أو الترجمة",
        ]).to_string(),
        OcrStatus::TimedOut => pick(i18n, [
            "等待识别结果超时，请重试", "等待識別結果逾時，請重試", "Timed out waiting for OCR result", "認識結果の待機がタイムアウトしました",
            "인식 결과 대기 시간 초과", "Zeitüberschreitung beim OCR", "Délai OCR dépassé", "Tiempo de espera OCR agotado",
            "Timeout risultato OCR", "Tempo limite do OCR esgotado", "Тайм-аут ожидания OCR", "Przekroczono czas OCR",
            "OCR zaman aşımı", "Hết thời gian chờ OCR", "Batas waktu OCR habis", "انتهت مهلة انتظار OCR",
        ]).to_string(),
        OcrStatus::LangSettingsOpened => pick(i18n, [
            "已打开 Windows 语言设置", "已開啟 Windows 語言設定", "Opened Windows Language Settings", "Windows 言語設定を開きました",
            "Windows 언어 설정을 열었습니다", "Spracheinstellungen geöffnet", "Paramètres de langue ouverts", "Ajustes de idioma abiertos",
            "Impostazioni lingua aperte", "Configurações de idioma abertas", "Открыты настройки языка", "Otwarto ustawienia języka",
            "Dil ayarları açıldı", "Đã mở cài đặt ngôn ngữ", "Pengaturan bahasa dibuka", "تم فتح إعدادات اللغة",
        ]).to_string(),
        OcrStatus::LangSettingsFailed => pick(i18n, [
            "无法打开 Windows 语言设置", "無法開啟 Windows 語言設定", "Unable to open Windows Language Settings", "Windows 言語設定を開けませんでした",
            "Windows 언어 설정을 열 수 없습니다", "Spracheinstellungen konnten nicht geöffnet werden", "Impossible d'ouvrir les paramètres", "No se pudieron abrir los ajustes",
            "Impossibile aprire le impostazioni", "Não foi possível abrir as configurações", "Не удалось открыть настройки языка", "Nie można otworzyć ustawień",
            "Dil ayarları açılamadı", "Không mở được cài đặt ngôn ngữ", "Gagal membuka pengaturan bahasa", "تعذّر فتح إعدادات اللغة",
        ]).to_string(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::i18n::LOCALE_SPECS;

    #[test]
    fn ocr_i18n_covers_all_16_locales_and_friendly_no_text() {
        for spec in LOCALE_SPECS {
            let cat = I18nCatalog::load(spec.code);
            assert_eq!(cat.is_rtl(), spec.code == "ar");
            for key in [
                OcrText::ChooseImage,
                OcrText::Language,
                OcrText::Engine,
                OcrText::PreviewFailed,
                OcrText::GlossaryPlaceholder,
            ] {
                let label = text(key, &cat);
                assert!(!label.trim().is_empty());
                if cat.is_rtl() {
                    assert!(label.chars().any(|ch| ('\u{0600}'..='\u{06ff}').contains(&ch)));
                }
            }
            let glossary = glossary_placeholder(&cat);
            if spec.code == "zh" {
                assert!(glossary.contains("术语表"));
            }
            let title = window_title(&cat);
            let no_text = text(OcrText::NoTextTitle, &cat);
            let hint = text(OcrText::NoTextHint, &cat);
            let offline = format_status(&OcrStatus::OfflineLocked, &cat);
            assert!(!title.is_empty() && !no_text.is_empty() && !hint.is_empty() && !offline.is_empty());
            assert!(!no_text.contains("no_text") && !no_text.contains("0x"));
            assert!(!offline.contains("result.json") && !offline.contains("pipe"));
            if spec.code == "zh" {
                assert!(no_text.contains("未检测到"));
            }
            if spec.code == "ar" {
                assert!(no_text.chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)));
                assert!(offline.chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)));
            }
        }
    }
}
