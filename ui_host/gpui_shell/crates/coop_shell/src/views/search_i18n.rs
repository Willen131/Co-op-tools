// Purpose: Standalone localization table for Omni Search view across all 16 locales + RTL.
// Entry: SearchStatus, localized category/placeholder/action/status helpers via I18nCatalog.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/search_i18n.rs (NU02 WRITE_LOCK).
// Ownership: Stateless read-only copy helpers; zero engineering/pipe/ID jargon in user UI.
// Thread: Pure read-only helpers invoked on UI-Thread render pass (Send+Sync safe).
// Failure: Unknown locales cleanly fall back to shared en.json or built-in English labels.

use crate::i18n::I18nCatalog;

use super::engine::{SearchCategory, SearchServiceStatus};

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum SearchStatus {
    Idle,
    Reordered { from: SearchCategory, to: SearchCategory },
    ProtectedProcess,
    CopiedMath(String),
    CopiedPath,
    RevealedInExplorer,
    QuickLookOpened(String),
    OpenFailed,
    CommandUnavailable,
    CommandFailed,
    OfflineBlocked,
    BookmarkFailed,
    ContentUnavailable,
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
            ("zh", "全局秒搜"),
            ("zh-TW", "全域秒搜"),
            ("ja", "クイック検索"),
            ("ko", "빠른 검색"),
            ("de", "Schnellsuche"),
            ("fr", "Recherche rapide"),
            ("es", "Búsqueda rápida"),
            ("it", "Ricerca rapida"),
            ("pt-BR", "Busca rápida"),
            ("ru", "Быстрый поиск"),
            ("pl", "Szybkie wyszukiwanie"),
            ("tr", "Hızlı Arama"),
            ("vi", "Tìm nhanh"),
            ("id", "Pencarian Cepat"),
            ("ar", "البحث السريع"),
        ],
        "Quick Search",
    );
    format!("Co-op Tools · {suffix}")
}

pub fn placeholder(i18n: &I18nCatalog) -> String {
    let base = pick16(
        i18n,
        [
            ("zh", "搜索文件、应用、命令…"),
            ("zh-TW", "搜尋檔案、應用、命令…"),
            ("ja", "ファイル・アプリ・コマンドを検索…"),
            ("ko", "파일, 앱, 명령 검색…"),
            ("de", "Dateien, Apps, Befehle suchen…"),
            ("fr", "Rechercher fichiers, apps, commandes…"),
            ("es", "Buscar archivos, apps, comandos…"),
            ("it", "Cerca file, app, comandi…"),
            ("pt-BR", "Pesquisar arquivos, apps, comandos…"),
            ("ru", "Поиск файлов, приложений и команд…"),
            ("pl", "Szukaj plików, aplikacji, poleceń…"),
            ("tr", "Dosya, uygulama, komut ara…"),
            ("vi", "Tìm tệp, ứng dụng, lệnh…"),
            ("id", "Cari file, aplikasi, perintah…"),
            ("ar", "ابحث في الملفات والتطبيقات والأوامر…"),
        ],
        "Search files, apps, commands…",
    );
    format!("{base} (ext: · in: · :port · =)")
}

pub fn clear_input_label(i18n: &I18nCatalog) -> String {
    pick16(
        i18n,
        [
            ("zh", "清空"), ("zh-TW", "清空"), ("ja", "クリア"), ("ko", "지우기"),
            ("de", "Leeren"), ("fr", "Effacer"), ("es", "Limpiar"), ("it", "Pulisci"),
            ("pt-BR", "Limpar"), ("ru", "Очистить"), ("pl", "Wyczyść"), ("tr", "Temizle"),
            ("vi", "Xóa"), ("id", "Hapus"), ("ar", "مسح"),
        ],
        "Clear",
    )
    .to_string()
}

pub fn locate_file_label(i18n: &I18nCatalog) -> String {
    pick16(
        i18n,
        [
            ("zh", "定位"), ("zh-TW", "定位"), ("ja", "場所を開く"), ("ko", "위치 열기"),
            ("de", "Im Ordner"), ("fr", "Afficher"), ("es", "Ubicar"), ("it", "Mostra"),
            ("pt-BR", "Localizar"), ("ru", "Показать"), ("pl", "Pokaż"), ("tr", "Konumu aç"),
            ("vi", "Mở thư mục"), ("id", "Buka folder"), ("ar", "إظهار"),
        ],
        "Locate",
    )
    .to_string()
}

pub fn category_label(i18n: &I18nCatalog, cat: SearchCategory) -> String {
    match cat {
        SearchCategory::Apps => i18n.tr("search.catApps", "Apps"),
        SearchCategory::Commands => pick16(
            i18n,
            [
                ("zh", "工具"), ("zh-TW", "工具"), ("ja", "ツール"), ("ko", "도구"),
                ("de", "Werkzeuge"), ("fr", "Outils"), ("es", "Herramientas"), ("it", "Strumenti"),
                ("pt-BR", "Ferramentas"), ("ru", "Инструменты"), ("pl", "Narzędzia"), ("tr", "Araçlar"),
                ("vi", "Công cụ"), ("id", "Alat"), ("ar", "الأدوات"),
            ],
            "Tools",
        ).to_string(),
        SearchCategory::Files => pick16(
            i18n,
            [
                ("zh", "文件"), ("zh-TW", "檔案"), ("ja", "ファイル"), ("ko", "파일"),
                ("de", "Dateien"), ("fr", "Fichiers"), ("es", "Archivos"), ("it", "File"),
                ("pt-BR", "Arquivos"), ("ru", "Файлы"), ("pl", "Pliki"), ("tr", "Dosyalar"),
                ("vi", "Tệp"), ("id", "File"), ("ar", "الملفات"),
            ],
            "Files",
        ).to_string(),
        SearchCategory::Content => i18n.tr("search.catContent", "Content"),
        SearchCategory::Bookmarks => i18n.tr("search.catBookmarks", "Bookmarks"),
        SearchCategory::Processes => pick16(
            i18n,
            [
                ("zh", "端口"), ("zh-TW", "連接埠"), ("ja", "ポート"), ("ko", "포트"),
                ("de", "Ports"), ("fr", "Ports"), ("es", "Puertos"), ("it", "Porte"),
                ("pt-BR", "Portas"), ("ru", "Порты"), ("pl", "Porty"), ("tr", "Portlar"),
                ("vi", "Cổng"), ("id", "Port"), ("ar", "المنافذ"),
            ],
            "Ports",
        ).to_string(),
    }
}

pub fn searching_empty(i18n: &I18nCatalog) -> String {
    i18n.tr("common.loading", "Searching…")
}

pub fn no_results_empty(i18n: &I18nCatalog) -> String {
    pick16(
        i18n,
        [
            ("zh", "无匹配结果"),
            ("zh-TW", "無符合結果"),
            ("ja", "一致する項目はありません"),
            ("ko", "일치하는 결과 없음"),
            ("de", "Keine Treffer"),
            ("fr", "Aucun résultat"),
            ("es", "Sin resultados"),
            ("it", "Nessun risultato"),
            ("pt-BR", "Nenhum resultado"),
            ("ru", "Ничего не найдено"),
            ("pl", "Brak wyników"),
            ("tr", "Sonuç bulunamadı"),
            ("vi", "Không có kết quả"),
            ("id", "Tidak ada hasil"),
            ("ar", "لا توجد نتائج"),
        ],
        "No matching results",
    )
    .to_string()
}

pub fn action_hint(i18n: &I18nCatalog, kind: &str) -> String {
    match kind {
        "protected" => pick16(
            i18n,
            [
                ("zh", "受保护"), ("zh-TW", "受保護"), ("ja", "保護対象"), ("ko", "보호됨"),
                ("de", "Geschützt"), ("fr", "Protégé"), ("es", "Protegido"), ("it", "Protetto"),
                ("pt-BR", "Protegido"), ("ru", "Защищён"), ("pl", "Chroniony"), ("tr", "Korumalı"),
                ("vi", "Được bảo vệ"), ("id", "Dilindungi"), ("ar", "محمي"),
            ],
            "Protected",
        )
        .to_string(),
        "confirm" => i18n.tr("common.confirm", "Confirm"),
        "preview" => preview_label(i18n),
        "copy" => i18n.tr("coop.toolbar.copy", "Copy"),
        _ => i18n.tr("coop.toolbar.open", "Open"),
    }
}

pub fn preview_label(i18n: &I18nCatalog) -> String {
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

pub fn port_close_label(i18n: &I18nCatalog) -> String {
    pick16(
        i18n,
        [
            ("zh", "优雅关闭"), ("zh-TW", "優雅關閉"), ("ja", "通常終了"), ("ko", "정상 종료"),
            ("de", "Schließen"), ("fr", "Fermer"), ("es", "Cerrar"), ("it", "Chiudi"),
            ("pt-BR", "Fechar"), ("ru", "Закрыть"), ("pl", "Zamknij"), ("tr", "Kapat"),
            ("vi", "Đóng"), ("id", "Tutup"), ("ar", "إغلاق لطيف"),
        ],
        "Close",
    )
    .to_string()
}

pub fn port_force_end_label(i18n: &I18nCatalog) -> String {
    pick16(
        i18n,
        [
            ("zh", "强制终止"), ("zh-TW", "強制終止"), ("ja", "強制終了"), ("ko", "강제 종료"),
            ("de", "Erzwingen"), ("fr", "Forcer"), ("es", "Forzar cierre"), ("it", "Termina"),
            ("pt-BR", "Forçar fim"), ("ru", "Завершить"), ("pl", "Wymuś"), ("tr", "Zorla kapat"),
            ("vi", "Buộc dừng"), ("id", "Paksa tutup"), ("ar", "إنهاء إجباري"),
        ],
        "Force end",
    )
    .to_string()
}

fn launch_errors(locale: &str) -> [&'static str; 4] {
    match locale {
        "zh" => ["此设备上找不到该 Windows 功能", "Windows 无法打开此项，请检查系统版本或访问权限", "纯离线模式下无法打开此项", "无法打开书签，请检查网址和默认浏览器"],
        "zh-TW" => ["此裝置找不到該 Windows 功能", "Windows 無法開啟此項目，請檢查系統版本或存取權限", "純離線模式下無法開啟此項目", "無法開啟書籤，請檢查網址和預設瀏覽器"],
        "ja" => ["この Windows 機能が見つかりません", "開けません。Windows のバージョンと権限を確認してください", "オフラインモードでは開けません", "URL と既定のブラウザーを確認してください"],
        "ko" => ["이 Windows 기능을 찾을 수 없습니다", "열 수 없습니다. Windows 버전과 권한을 확인하세요", "오프라인 모드에서는 열 수 없습니다", "주소와 기본 브라우저를 확인하세요"],
        "de" => ["Windows-Funktion nicht gefunden", "Öffnen fehlgeschlagen. Windows-Version und Berechtigungen prüfen.", "Im Offlinemodus gesperrt", "Adresse und Standardbrowser prüfen."],
        "fr" => ["Fonction Windows introuvable", "Ouverture impossible. Vérifiez la version de Windows et les autorisations.", "Bloqué en mode hors connexion", "Vérifiez l’adresse et le navigateur par défaut."],
        "es" => ["Función de Windows no disponible", "No se pudo abrir. Comprueba la versión de Windows y los permisos.", "Bloqueado en modo sin conexión", "Comprueba la dirección y el navegador predeterminado."],
        "it" => ["Funzionalità di Windows non trovata", "Apertura non riuscita. Controlla la versione di Windows e le autorizzazioni.", "Bloccato in modalità offline", "Controlla l’indirizzo e il browser predefinito."],
        "pt-BR" => ["Recurso do Windows não encontrado", "Falha ao abrir. Verifique a versão do Windows e as permissões.", "Bloqueado no modo offline", "Verifique o endereço e o navegador padrão."],
        "ru" => ["Компонент Windows не найден", "Не удалось открыть. Проверьте версию Windows и права доступа.", "Недоступно в автономном режиме", "Проверьте адрес и браузер по умолчанию."],
        "pl" => ["Nie znaleziono funkcji systemu Windows", "Nie można otworzyć. Sprawdź wersję systemu Windows i uprawnienia.", "Zablokowano w trybie offline", "Sprawdź adres i domyślną przeglądarkę."],
        "tr" => ["Windows özelliği bulunamadı", "Açılamadı. Windows sürümünü ve izinleri kontrol edin.", "Çevrimdışı modda engellendi", "Adresi ve varsayılan tarayıcıyı kontrol edin."],
        "vi" => ["Không tìm thấy tính năng Windows", "Không thể mở. Kiểm tra phiên bản Windows và quyền truy cập.", "Bị chặn ở chế độ ngoại tuyến", "Kiểm tra địa chỉ và trình duyệt mặc định."],
        "id" => ["Fitur Windows tidak ditemukan", "Gagal membuka. Periksa versi Windows dan izin.", "Diblokir dalam mode luring", "Periksa alamat dan browser default."],
        "ar" => ["تعذر العثور على ميزة Windows", "تعذر الفتح. تحقق من إصدار Windows والأذونات.", "محظور في وضع عدم الاتصال", "تحقق من العنوان والمتصفح الافتراضي."],
        _ => ["This Windows feature was not found on this device.", "Windows could not open this item. Check your version and permissions.", "Blocked in offline mode.", "Could not open bookmark. Check the address and default browser."],
    }
}

pub fn format_status(i18n: &I18nCatalog, status: &SearchStatus) -> Option<(bool, String)> {
    match status {
        SearchStatus::Idle => None,
        SearchStatus::Reordered { from, to } => {
            let a = category_label(i18n, *from);
            let b = category_label(i18n, *to);
            let msg = if i18n.is_rtl() { format!("{a} ← {b}") } else { format!("{a} → {b}") };
            Some((true, msg))
        }
        SearchStatus::ProtectedProcess => Some((
            false,
            pick16(
                i18n,
                [
                    ("zh", "系统关键进程受白名单保护，禁止结束"),
                    ("zh-TW", "系統關鍵處理程序受白名單保護，禁止結束"),
                    ("ja", "保護対象のシステムプロセスは終了できません"),
                    ("ko", "보호된 시스템 프로세스는 종료할 수 없습니다"),
                    ("de", "Geschützter Systemprozess kann nicht beendet werden"),
                    ("fr", "Impossible de terminer un processus système protégé"),
                    ("es", "No se puede finalizar un proceso del sistema protegido"),
                    ("it", "Impossibile terminare un processo di sistema protetto"),
                    ("pt-BR", "Processo de sistema protegido não pode ser encerrado"),
                    ("ru", "Защищённый системный процесс нельзя завершить"),
                    ("pl", "Chroniony proces systemowy nie może zostać zakończony"),
                    ("tr", "Korumalı sistem işlemi sonlandırılamaz"),
                    ("vi", "Không thể kết thúc tiến trình hệ thống được bảo vệ"),
                    ("id", "Proses sistem yang dilindungi tidak dapat dihentikan"),
                    ("ar", "عملية نظام محمية ولا يمكن إنهاؤها"),
                ],
                "Protected system process cannot be terminated",
            )
            .to_string(),
        )),
        SearchStatus::CopiedMath(ans) => Some((true, format!("{} {ans}", i18n.tr("coop.toolbar.copy", "Copied")))),
        SearchStatus::CopiedPath => Some((true, i18n.tr("search.copiedPath", "Path copied to clipboard"))),
        SearchStatus::RevealedInExplorer => Some((
            true,
            pick16(
                i18n,
                [
                    ("zh", "已在资源管理器中定位文件"), ("zh-TW", "已在檔案總管中定位檔案"),
                    ("ja", "エクスプローラーで表示しました"), ("ko", "탐색기에서 파일 위치를 열었습니다"),
                    ("de", "Im Explorer angezeigt"), ("fr", "Affiché dans l'Explorateur"),
                    ("es", "Mostrado en el Explorador"), ("it", "Mostrato in Esplora file"),
                    ("pt-BR", "Exibido no Explorador"), ("ru", "Показано в Проводнике"),
                    ("pl", "Pokazano w Eksploratorze"), ("tr", "Gezgin'de gösterildi"),
                    ("vi", "Đã hiển thị trong Explorer"), ("id", "Ditampilkan di Explorer"),
                    ("ar", "تم إظهار الملف في المستكشف"),
                ],
                "Revealed in File Explorer",
            )
            .to_string(),
        )),
        SearchStatus::QuickLookOpened(name) => Some((true, format!("{} · {name}", preview_label(i18n)))),
        SearchStatus::CommandUnavailable => Some((false, launch_errors(i18n.code())[0].into())),
        SearchStatus::CommandFailed => Some((false, launch_errors(i18n.code())[1].into())),
        SearchStatus::OfflineBlocked => Some((false, launch_errors(i18n.code())[2].into())),
        SearchStatus::BookmarkFailed => Some((false, launch_errors(i18n.code())[3].into())),
        SearchStatus::OpenFailed => Some((false, i18n.tr("coop.shell.failed", "Unable to open target"))),
        SearchStatus::ContentUnavailable => Some((false, i18n.tr("coop.shell.unavailable", "Content index unavailable"))),
        SearchStatus::IpcPending => Some((true, i18n.tr("coop.shell.pending", "Waiting for response"))),
        SearchStatus::IpcAccepted => Some((true, i18n.tr("coop.shell.accepted", "Request accepted"))),
        SearchStatus::IpcUnavailable => Some((false, i18n.tr("coop.shell.unavailable", "Unavailable"))),
        SearchStatus::IpcFailed => Some((false, i18n.tr("coop.shell.failed", "Request failed"))),
        SearchStatus::IpcOffline => Some((false, i18n.tr("coop.shell.offline", "No response. Check whether Co-op Tools is running."))),
    }
}

pub fn indexing_empty(i18n: &I18nCatalog, status: &SearchServiceStatus) -> Option<String> {
    if !status.is_indexing() {
        return None;
    }
    Some(
        pick16(
            i18n,
            [
                ("zh", "正在建立索引，结果将自动刷新…"),
                ("zh-TW", "正在建立索引，結果將自動重新整理…"),
                ("ja", "インデックス作成中、結果は自動更新されます…"),
                ("ko", "인덱싱 중, 결과가 자동으로 새로고침됩니다…"),
                ("de", "Indizierung läuft, Ergebnisse werden aktualisiert…"),
                ("fr", "Indexation en cours, mise à jour automatique…"),
                ("es", "Indexando, los resultados se actualizarán…"),
                ("it", "Indicizzazione in corso, aggiornamento automatico…"),
                ("pt-BR", "Indexando, resultados serão atualizados…"),
                ("ru", "Индексация, результаты обновятся автоматически…"),
                ("pl", "Indeksowanie, wyniki odświeżą się automatycznie…"),
                ("tr", "Dizinleniyor, sonuçlar otomatik yenilenecek…"),
                ("vi", "Đang lập chỉ mục, kết quả sẽ tự cập nhật…"),
                ("id", "Mengindeks, hasil akan diperbarui otomatis…"),
                ("ar", "جارٍ الفهرسة، سيتم تحديث النتائج تلقائياً…"),
            ],
            "Indexing files, results will refresh automatically…",
        )
        .to_string(),
    )
}

pub fn format_indexing_progress(
    i18n: &I18nCatalog,
    status: &SearchServiceStatus,
) -> Option<(bool, String)> {
    let SearchServiceStatus::UserIndexBuilding {
        priority_ready,
        user_volumes,
        user_entries,
    } = status
    else {
        return None;
    };
    let head = if *priority_ready {
        pick16(
            i18n,
            [
                ("zh", "常用目录已就绪 · 正在索引其余磁盘"),
                ("zh-TW", "常用目錄已就緒 · 正在索引其餘磁碟"),
                ("ja", "主要フォルダー準備完了 · 残りをインデックス中"),
                ("ko", "주요 폴더 준비됨 · 나머지 드라이브 인덱싱 중"),
                ("de", "Wichtige Ordner bereit · Weitere Laufwerke werden indiziert"),
                ("fr", "Dossiers courants prêts · Indexation des disques"),
                ("es", "Carpetas clave listas · Indexando unidades"),
                ("it", "Cartelle principali pronte · Indicizzazione unità"),
                ("pt-BR", "Pastas principais prontas · Indexando discos"),
                ("ru", "Основные папки готовы · Индексация дисков"),
                ("pl", "Główne foldery gotowe · Indeksowanie dysków"),
                ("tr", "Öncelikli klasörler hazır · Diskler dizinleniyor"),
                ("vi", "Thư mục chính đã sẵn sàng · Đang lập chỉ mục ổ đĩa"),
                ("id", "Folder utama siap · Mengindeks drive lainnya"),
                ("ar", "المجلدات الرئيسية جاهزة · جارٍ فهرسة الأقراص"),
            ],
            "Priority folders ready · Indexing remaining drives",
        )
    } else {
        pick16(
            i18n,
            [
                ("zh", "正在建立本地索引"),
                ("zh-TW", "正在建立本機索引"),
                ("ja", "ローカルインデックスを作成中"),
                ("ko", "로컬 인덱스 생성 중"),
                ("de", "Lokaler Index wird erstellt"),
                ("fr", "Construction de l'index local"),
                ("es", "Creando índice local"),
                ("it", "Creazione indice locale"),
                ("pt-BR", "Criando índice local"),
                ("ru", "Создание локального индекса"),
                ("pl", "Tworzenie lokalnego indeksu"),
                ("tr", "Yerel dizin oluşturuluyor"),
                ("vi", "Đang tạo chỉ mục cục bộ"),
                ("id", "Membangun indeks lokal"),
                ("ar", "جارٍ إنشاء الفهرس المحلي"),
            ],
            "Indexing local drives",
        )
    };
    let msg = match (*user_volumes > 0, *user_entries > 0) {
        (true, true) if i18n.code() == "zh" => format!("{head} · {user_volumes} 个磁盘 · {user_entries} 项"),
        (false, true) if i18n.code() == "zh" => format!("{head} · 已扫描 {user_entries} 项"),
        (true, true) => format!("{head} · {user_volumes} · {user_entries}"),
        (false, true) => format!("{head} · {user_entries}"),
        _ => format!("{head}…"),
    };
    Some((true, msg))
}
