// Purpose: Standalone localization table for QuickLook preview window across 16 locales + RTL.
// Entry: QuickLookStatus, header/body/action/status/error text helpers backed by I18nCatalog.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/quicklook_i18n.rs (NU02 WRITE_LOCK).
// Ownership: Stateless read-only localization helpers; zero pipe/ACK/raw OS error echo.
// Thread: Pure read-only helpers invoked on UI-Thread render pass (Send+Sync safe).
// Failure: Unknown locales and unknown errors cleanly fall back to safe localized messages.

use crate::i18n::I18nCatalog;

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum QuickLookStatus {
    Ready,
    Loading(String),
    Loaded { badge: String, size: String, path: String },
    CopiedPath,
    CopiedText,
    CopyFailed,
    RevealedInExplorer,
    LocateFailed,
    Zoom(u32),
    AbsolutePathRequired,
    IpcPending,
    IpcAccepted,
    IpcUnavailable,
    IpcFailed,
    IpcOffline,
}

fn pick16<'a>(i18n: &I18nCatalog, table: [(&'static str, &'a str); 15], en: &'a str) -> &'a str {
    let code = i18n.code();
    for (lang, text) in table {
        if lang == code {
            return text;
        }
    }
    en
}

pub fn window_title(i18n: &I18nCatalog) -> String {
    let suffix = pick16(
        i18n,
        [
            ("zh", "空格极速预览"), ("zh-TW", "空白鍵極速預覽"), ("ja", "クイックルック"),
            ("ko", "빠른 미리보기"), ("de", "Schnellvorschau"), ("fr", "Aperçu rapide"),
            ("es", "Vista rápida"), ("it", "Anteprima rapida"), ("pt-BR", "Visualização rápida"),
            ("ru", "Быстрый просмотр"), ("pl", "Szybki podgląd"), ("tr", "Hızlı Önizleme"),
            ("vi", "Xem nhanh"), ("id", "Pratinjau Cepat"), ("ar", "معاينة سريعة"),
        ],
        "QuickLook",
    );
    format!("Co-op Tools · {suffix}")
}

pub fn empty_header_title(i18n: &I18nCatalog) -> String {
    i18n.tr("search.menuQuickLook", "QuickLook Preview")
}

pub fn empty_header_badge(i18n: &I18nCatalog) -> String {
    pick16(
        i18n,
        [
            ("zh", "预览"), ("zh-TW", "預覽"), ("ja", "プレビュー"), ("ko", "미리보기"),
            ("de", "Vorschau"), ("fr", "Aperçu"), ("es", "Vista previa"), ("it", "Anteprima"),
            ("pt-BR", "Visualizar"), ("ru", "Просмотр"), ("pl", "Podgląd"), ("tr", "Önizleme"),
            ("vi", "Xem nhanh"), ("id", "Pratinjau"), ("ar", "معاينة"),
        ],
        "Preview",
    )
    .to_string()
}

pub fn loading_badge(i18n: &I18nCatalog) -> String {
    i18n.tr("common.loading", "Loading…")
}

pub fn empty_header_meta(i18n: &I18nCatalog) -> String {
    pick16(
        i18n,
        [
            ("zh", "等待选择文件"), ("zh-TW", "等待選取檔案"), ("ja", "ファイル待機中"),
            ("ko", "파일 선택 대기 중"), ("de", "Wartet auf Datei"), ("fr", "En attente d'un fichier"),
            ("es", "Esperando archivo"), ("it", "In attesa di file"), ("pt-BR", "Aguardando arquivo"),
            ("ru", "Ожидание файла"), ("pl", "Oczekiwanie na plik"), ("tr", "Dosya bekleniyor"),
            ("vi", "Đang chờ tệp"), ("id", "Menunggu file"), ("ar", "بانتظار تحديد ملف"),
        ],
        "Awaiting file path",
    )
    .to_string()
}

pub fn line_count_label(i18n: &I18nCatalog, count: usize, is_dir: bool) -> String {
    let unit = if is_dir {
        pick16(
            i18n,
            [
                ("zh", "项"), ("zh-TW", "項"), ("ja", "項目"), ("ko", "항목"),
                ("de", "Einträge"), ("fr", "éléments"), ("es", "elementos"), ("it", "elementi"),
                ("pt-BR", "itens"), ("ru", "эл."), ("pl", "elementów"), ("tr", "öğe"),
                ("vi", "mục"), ("id", "item"), ("ar", "عنصر"),
            ],
            "items",
        )
    } else {
        pick16(
            i18n,
            [
                ("zh", "行"), ("zh-TW", "行"), ("ja", "行"), ("ko", "줄"),
                ("de", "Zeilen"), ("fr", "lignes"), ("es", "líneas"), ("it", "righe"),
                ("pt-BR", "linhas"), ("ru", "строк"), ("pl", "wierszy"), ("tr", "satır"),
                ("vi", "dòng"), ("id", "baris"), ("ar", "سطر"),
            ],
            "lines",
        )
    };
    format!("{count} {unit}")
}

pub fn truncated_label(i18n: &I18nCatalog) -> String {
    pick16(
        i18n,
        [
            ("zh", "已截断预览"), ("zh-TW", "已截斷預覽"), ("ja", "一部省略"),
            ("ko", "일부 생략됨"), ("de", "Gekürzt"), ("fr", "Tronqué"),
            ("es", "Truncado"), ("it", "Troncato"), ("pt-BR", "Truncado"),
            ("ru", "Сокращено"), ("pl", "Skrócono"), ("tr", "Kısaltıldı"),
            ("vi", "Đã rút gọn"), ("id", "Dipotong"), ("ar", "مقتطع"),
        ],
        "Truncated",
    )
    .to_string()
}

pub fn viewer_button(i18n: &I18nCatalog) -> String {
    pick16(
        i18n,
        [
            ("zh", "用看图器打开"), ("zh-TW", "用看圖器開啟"), ("ja", "ビューアーで開く"),
            ("ko", "뷰어로 열기"), ("de", "Im Betrachter öffnen"), ("fr", "Ouvrir dans la visionneuse"),
            ("es", "Abrir en visor"), ("it", "Apri nel visualizzatore"), ("pt-BR", "Abrir no visualizador"),
            ("ru", "Открыть в просмотрщике"), ("pl", "Otwórz w przeglądarce"), ("tr", "Görüntüleyicide aç"),
            ("vi", "Mở trình xem ảnh"), ("id", "Buka di Penampil"), ("ar", "فتح في عارض الصور"),
        ],
        "Open in Photo Viewer",
    )
    .to_string()
}

pub fn pin_button(i18n: &I18nCatalog) -> String {
    i18n.tr("coop.toolbar.pin", "Pin")
}

pub fn locate_button(i18n: &I18nCatalog) -> String {
    pick16(
        i18n,
        [
            ("zh", "定位文件"), ("zh-TW", "定位檔案"), ("ja", "場所を開く"), ("ko", "위치 열기"),
            ("de", "Im Ordner"), ("fr", "Localiser"), ("es", "Ubicar"), ("it", "Mostra"),
            ("pt-BR", "Localizar"), ("ru", "Показать"), ("pl", "Pokaż"), ("tr", "Konum"),
            ("vi", "Mở thư mục"), ("id", "Lokasi"), ("ar", "الموقع"),
        ],
        "Locate",
    )
    .to_string()
}

pub fn parent_dir_button(i18n: &I18nCatalog) -> String {
    pick16(
        i18n,
        [
            ("zh", "返回上级"), ("zh-TW", "返回上層"), ("ja", "上の階層"), ("ko", "상위 폴더"),
            ("de", "Nach oben"), ("fr", "Dossier parent"), ("es", "Subir"), ("it", "Cartella sup."),
            ("pt-BR", "Voltar pasta"), ("ru", "Вверх"), ("pl", "W górę"), ("tr", "Üst klasör"),
            ("vi", "Thư mục cha"), ("id", "Ke atas"), ("ar", "المجلد الأعلى"),
        ],
        "Parent Folder",
    )
    .to_string()
}

pub fn viewer_card_hint(i18n: &I18nCatalog) -> String {
    pick16(
        i18n,
        [
            ("zh", "该专业图像格式由 41+ 格式看图器解码预览，点击下方按钮立即查看"),
            ("zh-TW", "此專業影像格式由 41+ 格式看圖器解碼預覽，點擊下方按鈕立即檢視"),
            ("ja", "この形式は 41+ 形式対応ビューアーで表示できます"),
            ("ko", "이 이미지 형식은 41+ 형식 지원 뷰어에서 확인할 수 있습니다"),
            ("de", "Dieses Bildformat wird im 41+-Format-Betrachter geöffnet"),
            ("fr", "Ce format d'image s'ouvre dans la visionneuse 41+ formats"),
            ("es", "Este formato se abre en el visor de 41+ formatos"),
            ("it", "Questo formato si apre nel visualizzatore da 41+ formati"),
            ("pt-BR", "Este formato abre no visualizador de 41+ formatos"),
            ("ru", "Этот формат открывается в просмотрщике 41+ форматов"),
            ("pl", "Ten format otworzysz w przeglądarce 41+ formatów"),
            ("tr", "Bu biçim 41+ biçimli görüntüleyicide açılır"),
            ("vi", "Định dạng ảnh này được mở bằng trình xem 41+ định dạng"),
            ("id", "Format gambar ini dibuka di penampil 41+ format"),
            ("ar", "يُعرض هذا التنسيق في عارض الصور الداعم لأكثر من 41 تنسيقاً"),
        ],
        "This format is decoded by the 41+ format Photo Viewer",
    )
    .to_string()
}

pub fn ocr_button(i18n: &I18nCatalog) -> String {
    i18n.tr("coop.toolbar.ocr", "OCR")
}

pub fn raw_toggle_button(i18n: &I18nCatalog, raw_mode: bool) -> String {
    if raw_mode {
        pick16(
            i18n,
            [
                ("zh", "渲染视图"), ("zh-TW", "呈現檢視"), ("ja", "プレビュー"), ("ko", "렌더링"),
                ("de", "Gerendert"), ("fr", "Rendu"), ("es", "Renderizado"), ("it", "Renderizzato"),
                ("pt-BR", "Renderizado"), ("ru", "Просмотр"), ("pl", "Widok"), ("tr", "İşlenmiş"),
                ("vi", "Hiển thị"), ("id", "Tampilan"), ("ar", "معروض"),
            ],
            "Rendered",
        )
        .to_string()
    } else {
        pick16(
            i18n,
            [
                ("zh", "源码"), ("zh-TW", "原始碼"), ("ja", "ソース"), ("ko", "원본"),
                ("de", "Quelltext"), ("fr", "Source"), ("es", "Código"), ("it", "Sorgente"),
                ("pt-BR", "Código"), ("ru", "Исходник"), ("pl", "Źródło"), ("tr", "Kaynak"),
                ("vi", "Mã nguồn"), ("id", "Sumber"), ("ar", "المصدر"),
            ],
            "Raw",
        )
        .to_string()
    }
}

pub fn copy_path_button(i18n: &I18nCatalog) -> String {
    i18n.tr("search.copyPath", "Copy Path")
}

pub fn loading_body(i18n: &I18nCatalog) -> String {
    i18n.tr("common.loading", "Loading preview…")
}

pub fn ready_title(i18n: &I18nCatalog) -> String {
    pick16(
        i18n,
        [
            ("zh", "空格极速预览就绪"), ("zh-TW", "空白鍵極速預覽就緒"), ("ja", "クイックルック準備完了"),
            ("ko", "빠른 미리보기 준비됨"), ("de", "Schnellvorschau bereit"), ("fr", "Aperçu rapide prêt"),
            ("es", "Vista rápida lista"), ("it", "Anteprima rapida pronta"), ("pt-BR", "Visualização pronta"),
            ("ru", "Быстрый просмотр готов"), ("pl", "Szybki podgląd gotowy"), ("tr", "Hızlı Önizleme hazır"),
            ("vi", "Xem nhanh sẵn sàng"), ("id", "Pratinjau Cepat siap"), ("ar", "المعاينة السريعة جاهزة"),
        ],
        "QuickLook Ready",
    )
    .to_string()
}

pub fn ready_subtitle(i18n: &I18nCatalog) -> String {
    pick16(
        i18n,
        [
            ("zh", "选中文件后按空格即可预览代码、Markdown、JSON、CSV、图片与目录"),
            ("zh-TW", "選取檔案後按空白鍵即可預覽程式碼、Markdown、JSON、CSV、圖片與目錄"),
            ("ja", "ファイルを選択して Space キーでコード・Markdown・JSON・CSV・画像・フォルダをプレビュー"),
            ("ko", "파일을 선택하고 Space 키를 눌러 코드, Markdown, JSON, CSV, 이미지 및 폴더 미리보기"),
            ("de", "Datei wählen und Leertaste drücken für Code, Markdown, JSON, CSV, Bilder & Ordner"),
            ("fr", "Sélectionnez un fichier et appuyez sur Espace pour prévisualiser code, Markdown, JSON, CSV, images"),
            ("es", "Selecciona un archivo y pulsa Espacio para previsualizar código, Markdown, JSON, CSV e imágenes"),
            ("it", "Seleziona un file e premi Spazio per l'anteprima di codice, Markdown, JSON, CSV e immagini"),
            ("pt-BR", "Selecione um arquivo e pressione Espaço para visualizar código, Markdown, JSON, CSV e imagens"),
            ("ru", "Выберите файл и нажмите Пробел для просмотра кода, Markdown, JSON, CSV, изображений и папок"),
            ("pl", "Wybierz plik i naciśnij Spację, aby podejrzeć kod, Markdown, JSON, CSV, obrazy i foldery"),
            ("tr", "Kod, Markdown, JSON, CSV, resim ve klasör önizlemesi için dosya seçip Boşluk tuşuna basın"),
            ("vi", "Chọn tệp và nhấn Space để xem nhanh mã nguồn, Markdown, JSON, CSV, ảnh và thư mục"),
            ("id", "Pilih file lalu tekan Spasi untuk pratinjau kode, Markdown, JSON, CSV, gambar & folder"),
            ("ar", "حدّد أي ملف واضغط المسافة لمعاينة الشيفرة وMarkdown وJSON وCSV والصور والمجلدات"),
        ],
        "Select any file and press Space to preview code, Markdown, JSON, CSV, images & folders",
    )
    .to_string()
}

pub fn empty_dir_title(i18n: &I18nCatalog) -> String {
    pick16(
        i18n,
        [
            ("zh", "此文件夹为空"), ("zh-TW", "此資料夾為空"), ("ja", "このフォルダは空です"),
            ("ko", "이 폴더는 비어 있습니다"), ("de", "Dieser Ordner ist leer"), ("fr", "Ce dossier est vide"),
            ("es", "Esta carpeta está vacía"), ("it", "Questa cartella è vuota"), ("pt-BR", "Esta pasta está vazia"),
            ("ru", "Эта папка пуста"), ("pl", "Ten folder jest pusty"), ("tr", "Bu klasör boş"),
            ("vi", "Thư mục này trống"), ("id", "Folder ini kosong"), ("ar", "هذا المجلد فارغ"),
        ],
        "This folder is empty",
    )
    .to_string()
}

pub fn empty_file_title(i18n: &I18nCatalog) -> String {
    pick16(
        i18n,
        [
            ("zh", "文件内容为空"), ("zh-TW", "檔案內容為空"), ("ja", "ファイルは空です"),
            ("ko", "파일이 비어 있습니다"), ("de", "Datei ist leer"), ("fr", "Le fichier est vide"),
            ("es", "El archivo está vacío"), ("it", "Il file è vuoto"), ("pt-BR", "O arquivo está vazio"),
            ("ru", "Файл пуст"), ("pl", "Plik jest pusty"), ("tr", "Dosya boş"),
            ("vi", "Tệp trống"), ("id", "File kosong"), ("ar", "الملف فارغ"),
        ],
        "This file is empty",
    )
    .to_string()
}

pub fn dir_badge(i18n: &I18nCatalog) -> String {
    pick16(
        i18n,
        [
            ("zh", "文件夹"), ("zh-TW", "資料夾"), ("ja", "フォルダ"), ("ko", "폴더"),
            ("de", "Ordner"), ("fr", "Dossier"), ("es", "Carpeta"), ("it", "Cartella"),
            ("pt-BR", "Pasta"), ("ru", "Папка"), ("pl", "Folder"), ("tr", "Klasör"),
            ("vi", "Thư mục"), ("id", "Folder"), ("ar", "مجلد"),
        ],
        "Folder",
    )
    .to_string()
}

pub fn format_error(i18n: &I18nCatalog, raw: &str) -> String {
    if let Some(code) = raw.strip_prefix("UNREADABLE_PATH:") {
        return match code {
            "NOT_FOUND" => pick16(
                i18n,
                [
                    ("zh", "找不到目标文件或文件夹"), ("zh-TW", "找不到目標檔案或資料夾"),
                    ("ja", "対象のファイルまたはフォルダが見つかりません"), ("ko", "대상 파일 또는 폴더를 찾을 수 없습니다"),
                    ("de", "Datei oder Ordner nicht gefunden"), ("fr", "Fichier ou dossier introuvable"),
                    ("es", "Archivo o carpeta no encontrado"), ("it", "File o cartella non trovato"),
                    ("pt-BR", "Arquivo ou pasta não encontrado"), ("ru", "Файл или папка не найдены"),
                    ("pl", "Nie znaleziono pliku ani folderu"), ("tr", "Dosya veya klasör bulunamadı"),
                    ("vi", "Không tìm thấy tệp hoặc thư mục"), ("id", "File atau folder tidak ditemukan"),
                    ("ar", "تعذّر العثور على الملف أو المجلد"),
                ],
                "File or folder not found",
            )
            .to_string(),
            "PERMISSION_DENIED" => pick16(
                i18n,
                [
                    ("zh", "没有权限访问此路径"), ("zh-TW", "沒有權限存取此路徑"),
                    ("ja", "このパスへのアクセス権限がありません"), ("ko", "이 경로에 접근할 권한이 없습니다"),
                    ("de", "Keine Berechtigung für diesen Pfad"), ("fr", "Accès refusé à ce chemin"),
                    ("es", "Sin permiso para acceder a esta ruta"), ("it", "Accesso negato a questo percorso"),
                    ("pt-BR", "Sem permissão para acessar este caminho"), ("ru", "Нет доступа к этому пути"),
                    ("pl", "Brak uprawnień do tej ścieżki"), ("tr", "Bu yola erişim izni yok"),
                    ("vi", "Không có quyền truy cập đường dẫn này"), ("id", "Tidak ada izin mengakses jalur ini"),
                    ("ar", "لا توجد صلاحية للوصول إلى هذا المسار"),
                ],
                "Permission denied for this path",
            )
            .to_string(),
            _ => pick16(
                i18n,
                [
                    ("zh", "无法访问目标路径"), ("zh-TW", "無法存取目標路徑"),
                    ("ja", "対象パスにアクセスできません"), ("ko", "대상 경로에 접근할 수 없습니다"),
                    ("de", "Pfad kann nicht gelesen werden"), ("fr", "Impossible d'accéder au chemin"),
                    ("es", "No se puede acceder a la ruta"), ("it", "Impossibile accedere al percorso"),
                    ("pt-BR", "Não foi possível acessar o caminho"), ("ru", "Не удалось открыть путь"),
                    ("pl", "Nie można odczytać ścieżki"), ("tr", "Hedef yol okunamadı"),
                    ("vi", "Không thể truy cập đường dẫn"), ("id", "Tidak dapat membaca jalur"),
                    ("ar", "تعذّرت قراءة المسار"),
                ],
                "Unable to access target path",
            )
            .to_string(),
        };
    }
    if let Some(code) = raw.strip_prefix("READ_FAILED:") {
        if code == "PERMISSION_DENIED" {
            return format_error(i18n, "UNREADABLE_PATH:PERMISSION_DENIED");
        }
        return pick16(
            i18n,
            [
                ("zh", "读取文件内容失败"), ("zh-TW", "讀取檔案內容失敗"),
                ("ja", "ファイルの読み込みに失敗しました"), ("ko", "파일을 읽지 못했습니다"),
                ("de", "Datei konnte nicht gelesen werden"), ("fr", "Échec de lecture du fichier"),
                ("es", "Error al leer el archivo"), ("it", "Impossibile leggere il file"),
                ("pt-BR", "Falha ao ler o arquivo"), ("ru", "Не удалось прочитать файл"),
                ("pl", "Nie udało się odczytać pliku"), ("tr", "Dosya okunamadı"),
                ("vi", "Không thể đọc nội dung tệp"), ("id", "Gagal membaca file"),
                ("ar", "فشلت قراءة الملف"),
            ],
            "Failed to read file",
        )
        .to_string();
    }
    // Never echo unknown raw internal error strings to the user UI.
    pick16(
        i18n,
        [
            ("zh", "无法预览此文件"), ("zh-TW", "無法預覽此檔案"),
            ("ja", "このファイルはプレビューできません"), ("ko", "이 파일을 미리 볼 수 없습니다"),
            ("de", "Vorschau für diese Datei nicht verfügbar"), ("fr", "Impossible de prévisualiser ce fichier"),
            ("es", "No se puede previsualizar este archivo"), ("it", "Impossibile visualizzare l'anteprima del file"),
            ("pt-BR", "Não é possível visualizar este arquivo"), ("ru", "Не удалось выполнить предпросмотр файла"),
            ("pl", "Nie można wyświetlić podglądu tego pliku"), ("tr", "Bu dosya önizlenemiyor"),
            ("vi", "Không thể xem nhanh tệp này"), ("id", "Tidak dapat mempratinjau file ini"),
            ("ar", "تعذّرت معاينة هذا الملف"),
        ],
        "Unable to preview this file",
    )
    .to_string()
}

pub fn format_status(i18n: &I18nCatalog, status: &QuickLookStatus) -> (bool, String) {
    match status {
        QuickLookStatus::Ready => (
            true,
            pick16(
                i18n,
                [
                    ("zh", "就绪 · 按 Space / Esc 关闭预览"), ("zh-TW", "就緒 · 按 Space / Esc 關閉預覽"),
                    ("ja", "準備完了 · Space / Esc で閉じる"), ("ko", "준비됨 · Space / Esc로 닫기"),
                    ("de", "Bereit · Space / Esc zum Schließen"), ("fr", "Prêt · Espace / Échap pour fermer"),
                    ("es", "Listo · Pulsa Espacio / Esc para cerrar"), ("it", "Pronto · Spazio / Esc per chiudere"),
                    ("pt-BR", "Pronto · Espaço / Esc para fechar"), ("ru", "Готово · Пробел / Esc для закрытия"),
                    ("pl", "Gotowy · Spacja / Esc, aby zamknąć"), ("tr", "Hazır · Kapatmak için Space / Esc"),
                    ("vi", "Sẵn sàng · Nhấn Space / Esc để đóng"), ("id", "Siap · Tekan Space / Esc untuk tutup"),
                    ("ar", "جاهز · اضغط Space أو Esc للإغلاق"),
                ],
                "Ready · Press Space / Esc to close",
            )
            .to_string(),
        ),
        QuickLookStatus::Loading(name) => (true, format!("{} {name}", loading_badge(i18n))),
        QuickLookStatus::Loaded { badge, size, path } => (true, format!("{badge} · {size} · {path}")),
        QuickLookStatus::CopiedPath => (true, i18n.tr("search.copiedPath", "File path copied to clipboard")),
        QuickLookStatus::CopiedText => (true, i18n.tr("extension.copySuccess", "Copied to clipboard")),
        QuickLookStatus::CopyFailed => (false, i18n.tr("searchExternal.copyFailedToast", "Copy failed")),
        QuickLookStatus::RevealedInExplorer => (
            true,
            pick16(
                i18n,
                [
                    ("zh", "已在资源管理器中定位文件"), ("zh-TW", "已在檔案總管中定位檔案"),
                    ("ja", "エクスプローラーで表示しました"), ("ko", "탐색기에서 열었습니다"),
                    ("de", "Im Explorer angezeigt"), ("fr", "Affiché dans l'Explorateur"),
                    ("es", "Mostrado en el Explorador"), ("it", "Mostrato in Esplora file"),
                    ("pt-BR", "Exibido no Explorador"), ("ru", "Показано в Проводнике"),
                    ("pl", "Pokazano w Eksploratorze"), ("tr", "Gezgin'de gösterildi"),
                    ("vi", "Đã hiển thị trong Explorer"), ("id", "Ditampilkan di Explorer"),
                    ("ar", "تم الإظهار في المستكشف"),
                ],
                "Revealed in File Explorer",
            )
            .to_string(),
        ),
        QuickLookStatus::LocateFailed => (false, i18n.tr("coop.shell.failed", "Unable to locate target")),
        QuickLookStatus::Zoom(pct) => (true, format!("{pct}%")),
        QuickLookStatus::AbsolutePathRequired => (false, i18n.tr("coop.shell.image", "Choose an image to open")),
        QuickLookStatus::IpcPending => (true, i18n.tr("coop.shell.pending", "Waiting for response")),
        QuickLookStatus::IpcAccepted => (true, i18n.tr("coop.shell.accepted", "Request accepted")),
        QuickLookStatus::IpcUnavailable => (false, i18n.tr("coop.shell.unavailable", "Unavailable")),
        QuickLookStatus::IpcFailed => (false, i18n.tr("coop.shell.failed", "Request failed")),
        QuickLookStatus::IpcOffline => (
            false,
            i18n.tr("coop.shell.offline", "No response. Check whether Co-op Tools is running."),
        ),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::i18n::I18nCatalog;

    #[test]
    fn quicklook_i18n_multilingual_and_error_formatting() {
        let has_cjk = |s: &str| s.chars().any(|c| ('\u{4E00}'..='\u{9FFF}').contains(&c));
        for code in ["en", "ar", "de", "ja", "fr"] {
            let cat = I18nCatalog::load(code);
            let (_, ready) = format_status(&cat, &QuickLookStatus::Ready);
            assert!(!ready.is_empty());
            if code != "ja" {
                assert!(!has_cjk(&ready), "{code} ready leaked CJK: {ready}");
                assert!(!has_cjk(&ready_title(&cat)));
            }
            let err = format_error(&cat, "UNREADABLE_PATH:PERMISSION_DENIED");
            assert!(!err.contains("PERMISSION_DENIED"));
            let unknown = format_error(&cat, "INTERNAL_SECRET_RAW_ERROR_42");
            assert!(!unknown.contains("INTERNAL_SECRET_RAW_ERROR_42"));
            assert!(!unknown.is_empty());
        }
        let ar = I18nCatalog::load("ar");
        assert!(ar.is_rtl());
        assert_ne!(raw_toggle_button(&ar, false), "Raw");
        assert_ne!(empty_dir_title(&I18nCatalog::load("de")), "This folder is empty");
    }
}
