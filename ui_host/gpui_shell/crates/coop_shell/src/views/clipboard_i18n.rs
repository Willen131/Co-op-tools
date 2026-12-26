// Purpose: 16-locale localization and clean status formatting for Clipboard & TextExpander drawer.
// Entry: text(), format_status(), format_relative_age_i18n(), format_queue_bar(), ClipboardStatus.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_i18n.rs (N-05 WRITE_LOCK).
// Ownership: Self-contained Clipboard/Expander string table complementing resources/i18n/locales/*.json.
// Thread: Pure read-only lookup functions safe on any thread.
// Failure: Unknown locale codes fall back to English; never exposes pipe paths, ACK seqs, or OS errors.

use std::io;
use std::time::{SystemTime, UNIX_EPOCH};

use crate::i18n::I18nCatalog;
use crate::kernel_ipc::KernelStatus;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(super) enum ClipboardStatus {
    Idle,
    Connecting,
    LoadedHistory(usize),
    LoadedRules(usize, usize),
    Pending,
    Completed,
    ConfirmRemoveRule,
    NeedTrigger,
    ServiceOffline,
    HostBusy,
    ModuleDisabled,
    InvalidRequest,
    QueryTooLong,
    Unsupported,
    ActionFailed,
    ReplyTimeout,
    ReplyFailed,
}

impl ClipboardStatus {
    pub(super) fn is_ok(self) -> bool {
        matches!(
            self,
            Self::Idle
                | Self::Connecting
                | Self::LoadedHistory(_)
                | Self::LoadedRules(_, _)
                | Self::Pending
                | Self::Completed
                | Self::ConfirmRemoveRule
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
            io::ErrorKind::TimedOut => Self::ReplyTimeout,
            _ => Self::ReplyFailed,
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
pub(super) enum ClipText {
    PasteNext,
    RenamePrompt,
    GroupPrompt,
    EmptyHistory,
    NoMatches,
    EmptyPhrases,
    ClearFilter,
    Retry,
    PausedHint,
    EnableNow,
    FocusKept,
    NewRule,
    RuleEnabled,
    KeepDelim,
    CaseMatch,
    WidthMatch,
    LoadMore,
    AutoExpand,
    PreviewPlaceholder,
    PreviewBtn,
    ModeImmediate,
    ModeDelimiter,
    PreviewTitle,
    PreviewExpand,
    PreviewCollapse,
    PreviewLoading,
    ActionPin,
    ActionUnpin,
    ActionQueueAdd,
    ActionQueueRemove,
    ActionRename,
    ActionGroup,
    TruncatedHint,
}

pub(super) fn kind_label(kind: &str, i18n: &I18nCatalog) -> String {
    match kind {
        "png" | "dib" => i18n.tr("clipboard.filterImage", "Image"),
        "files" => i18n.tr("clipboard.filterFiles", "Files"),
        _ => i18n.tr("clipboard.filterText", "Text"),
    }
}

pub(super) fn text(key: ClipText, i18n: &I18nCatalog) -> &'static str {
    match key {
        ClipText::PasteNext => pick(i18n, [
            "粘贴下一条", "貼上下一筆", "Paste Next", "次を貼り付け",
            "다음 붙여넣기", "Nächstes einfügen", "Coller suivant", "Pegar siguiente",
            "Incolla successivo", "Colar próximo", "Вставить след.", "Wklej następny",
            "Sonrakini yapıştır", "Dán tiếp", "Tempel berikutnya", "لصق التالي",
        ]),
        ClipText::RenamePrompt => pick(i18n, [
            "重命名条目（回车保存）", "重新命名項目（Enter 儲存）", "Rename entry (Enter)", "名前を変更（Enter で保存）",
            "항목 이름 변경 (Enter)", "Eintrag umbenennen (Enter)", "Renommer l'élément (Entrée)", "Renombrar elemento (Enter)",
            "Rinomina elemento (Invio)", "Renomear item (Enter)", "Переименовать запись (Enter)", "Zmień nazwę (Enter)",
            "Öğeyi yeniden adlandır (Enter)", "Đổi tên mục (Enter)", "Ganti nama item (Enter)", "إعادة تسمية العنصر (Enter)",
        ]),
        ClipText::GroupPrompt => pick(i18n, [
            "设置分组名称（回车保存）", "設定分組名稱（Enter 儲存）", "Set group name (Enter)", "グループ名を設定（Enter で保存）",
            "그룹 이름 설정 (Enter)", "Gruppenname festlegen (Enter)", "Nom du groupe (Entrée)", "Nombre del grupo (Enter)",
            "Imposta nome gruppo (Invio)", "Definir nome do grupo (Enter)", "Задать имя группы (Enter)", "Ustaw nazwę grupy (Enter)",
            "Grup adı belirle (Enter)", "Đặt tên nhóm (Enter)", "Atur nama grup (Enter)", "تعيين اسم المجموعة (Enter)",
        ]),
        ClipText::EmptyHistory => pick(i18n, [
            "暂无可显示的剪贴板记录", "目前沒有可顯示的剪貼簿記錄", "No clipboard entries available", "表示できるクリップボード履歴がありません",
            "표시할 클립보드 기록이 없습니다", "Keine Zwischenablage-Einträge vorhanden", "Aucun élément dans le presse-papiers", "No hay elementos en el portapapeles",
            "Nessuna voce negli appunti", "Nenhum item na área de transferência", "Нет записей в буфере обмена", "Brak wpisów w schowku",
            "Gösterilecek pano kaydı yok", "Chưa có mục lịch sử bảng nhớ tạm", "Belum ada riwayat papan klip", "لا توجد عناصر متاحة في الحافظة",
        ]),
        ClipText::NoMatches => pick(i18n, [
            "未找到匹配的剪贴板记录", "找不到相符的剪貼簿記錄", "No matching entries found", "一致する履歴が見つかりません",
            "일치하는 기록이 없습니다", "Keine passenden Einträge gefunden", "Aucun résultat correspondant", "No se encontraron coincidencias",
            "Nessuna corrispondenza trovata", "Nenhum item correspondente", "Совпадений не найдено", "Brak pasujących wpisów",
            "Eşleşen kayıt bulunamadı", "Không tìm thấy mục phù hợp", "Tidak ada hasil yang cocok", "لا توجد نتائج مطابقة",
        ]),
        ClipText::EmptyPhrases => pick(i18n, [
            "暂无短语规则，可在上方填写并保存", "目前沒有短語規則，可在上方新增儲存", "No snippets yet — create one above", "定型文はまだありません。上で作成できます",
            "등록된 문구가 없습니다. 위에서 추가하세요", "Noch keine Bausteine vorhanden", "Aucun extrait — créez-en un ci-dessus", "Aún no hay frases — crea una arriba",
            "Nessuna frase — creane una sopra", "Sem trechos — crie um acima", "Фраз пока нет — добавьте выше", "Brak fraz — dodaj powyżej",
            "Henüz kural yok — yukarıdan ekleyin", "Chưa có cụm từ — tạo ở trên", "Belum ada frasa — buat di atas", "لا توجد عبارات بعد — أنشئ واحدة بالأعلى",
        ]),
        ClipText::ClearFilter => pick(i18n, [
            "清除筛选", "清除篩選", "Clear Filter", "絞り込みを解除",
            "필터 지우기", "Filter leeren", "Effacer le filtre", "Limpiar filtro",
            "Cancella filtro", "Limpar filtro", "Сбросить фильтр", "Wyczyść filtr",
            "Filtreyi temizle", "Xóa bộ lọc", "Hapus filter", "مسح التصفية",
        ]),
        ClipText::Retry => pick(i18n, [
            "重试", "重試", "Retry", "再試行",
            "다시 시도", "Erneut versuchen", "Réessayer", "Reintentar",
            "Riprova", "Tentar novamente", "Повторить", "Ponów",
            "Tekrar dene", "Thử lại", "Coba lagi", "إعادة المحاولة",
        ]),
        ClipText::PausedHint => pick(i18n, [
            "剪贴板记录已暂停", "剪貼簿記錄已暫停", "Clipboard capture is paused", "履歴の記録は一時停止中です",
            "클립보드 기록이 일시 중지됨", "Aufzeichnung pausiert", "Capture en pause", "Captura en pausa",
            "Acquisizione in pausa", "Captura pausada", "Запись приостановлена", "Zapis wstrzymany",
            "Pano kaydı duraklatıldı", "Đã tạm dừng ghi", "Perekaman dijeda", "تم إيقاف الالتقاط مؤقتاً",
        ]),
        ClipText::EnableNow => pick(i18n, [
            "开启记录", "開啟記錄", "Resume", "記録を再開",
            "기록 재개", "Aktivieren", "Activer", "Activar",
            "Attiva", "Ativar", "Включить", "Włącz",
            "Etkinleştir", "Bật lại", "Aktifkan", "تفعيل",
        ]),
        ClipText::FocusKept => pick(i18n, [
            "目标窗口保持焦点", "目標視窗保持焦點", "Focus stays in target", "元のウィンドウを維持",
            "대상 창 포커스 유지", "Fokus bleibt erhalten", "Focus conservé", "Foco conservado",
            "Focus mantenuto", "Foco mantido", "Фокус сохраняется", "Fokus zachowany",
            "Odak korunur", "Giữ nguyên tiêu điểm", "Fokus tetap terjaga", "يبقى التركيز في الهدف",
        ]),
        ClipText::NewRule => pick(i18n, [
            "新建", "新增", "New", "新規",
            "새로 만들기", "Neu", "Nouveau", "Nuevo",
            "Nuovo", "Novo", "Новая", "Nowa",
            "Yeni", "Mới", "Baru", "جديد",
        ]),
        ClipText::RuleEnabled => pick(i18n, [
            "启用", "啟用", "Enabled", "有効",
            "사용", "Aktiv", "Activé", "Activa",
            "Attiva", "Ativa", "Вкл.", "Aktywna",
            "Etkin", "Bật", "Aktif", "مفعّلة",
        ]),
        ClipText::KeepDelim => pick(i18n, [
            "保留分隔符", "保留分隔符", "Keep Delim", "区切り保持",
            "구분자 유지", "Trenn. behalten", "Garder sép.", "Mant. sep.",
            "Tieni sep.", "Manter sep.", "Ост. разд.", "Zachowaj sep.",
            "Ayırıcıyı koru", "Giữ dấu tách", "Simpan pemisah", "حفظ الفاصل",
        ]),
        ClipText::CaseMatch => pick(i18n, [
            "区分大小写", "區分大小寫", "Match Case", "大文字小文字",
            "대소문자", "Groß/Klein", "Casse", "Mayús/minús",
            "Maiusc/minusc", "Maiúsc/minúsc", "Регистр", "Wielkość liter",
            "Büyük/küçük", "Phân biệt hoa", "Peka huruf", "حالة الأحرف",
        ]),
        ClipText::WidthMatch => pick(i18n, [
            "区分全半角", "區分全半形", "Match Width", "全半角区別",
            "전각/반각", "Breite", "Largeur", "Ancho",
            "Larghezza", "Largura", "Ширина", "Szerokość",
            "Genişlik", "Độ rộng", "Lebar", "العرض",
        ]),
        ClipText::LoadMore => pick(i18n, [
            "加载更多历史", "載入更多歷史", "Load More", "さらに読み込む",
            "더 불러오기", "Mehr laden", "Charger plus", "Cargar más",
            "Carica altri", "Carregar mais", "Загрузить ещё", "Wczytaj więcej",
            "Daha fazla yükle", "Tải thêm", "Muat lebih banyak", "تحميل المزيد",
        ]),
        ClipText::AutoExpand => pick(i18n, [
            "自动短语展开", "自動短語展開", "Auto Expand", "自動展開",
            "자동 확장", "Auto-Erweiterung", "Expansion auto", "Autoexpansión",
            "Espansione auto", "Expansão auto", "Автоподстановка", "Autouzupełnianie",
            "Otomatik genişlet", "Tự động mở rộng", "Ekspansi otomatis", "توسيع تلقائي",
        ]),
        ClipText::PreviewPlaceholder => pick(i18n, [
            "点击预览查看宏展开效果", "點擊預覽檢視巨集展開效果", "Click Preview to test macro expansion", "プレビューでマクロ展開を確認",
            "미리보기를 눌러 매크로 확장 확인", "Auf Vorschau klicken zum Testen", "Cliquez sur Aperçu pour tester", "Pulsa Vista previa para probar",
            "Fai clic su Anteprima per testare", "Clique em Prévia para testar", "Нажмите Предпросмотр для проверки", "Kliknij Podgląd, aby sprawdzić",
            "Makro önizlemesi için tıklayın", "Nhấn Xem trước để thử mở rộng", "Klik Pratinjau untuk menguji", "انقر على معاينة لاختبار التوسيع",
        ]),
        ClipText::PreviewBtn => pick(i18n, [
            "预览", "預覽", "Preview", "プレビュー",
            "미리보기", "Vorschau", "Aperçu", "Vista previa",
            "Anteprima", "Prévia", "Предпросмотр", "Podgląd",
            "Önizle", "Xem trước", "Pratinjau", "معاينة",
        ]),
        ClipText::ModeImmediate => pick(i18n, [
            "立即", "立即", "Immediate", "即時",
            "즉시", "Sofort", "Immédiat", "Inmediato",
            "Immediato", "Imediato", "Сразу", "Natychmiast",
            "Anında", "Ngay lập tức", "Langsung", "فوري",
        ]),
        ClipText::ModeDelimiter => pick(i18n, [
            "分隔符", "分隔符", "Delimiter", "区切り文字",
            "구분자", "Trennzeichen", "Délimiteur", "Delimitador",
            "Delimitatore", "Delimitador", "Разделитель", "Separator",
            "Ayırıcı", "Dấu tách", "Pemisah", "بفاصل",
        ]),
        ClipText::PreviewTitle => pick(i18n, [
            "预览", "預覽", "Preview", "プレビュー",
            "미리보기", "Vorschau", "Aperçu", "Vista previa",
            "Anteprima", "Prévia", "Предпросмотр", "Podgląd",
            "Önizleme", "Xem trước", "Pratinjau", "معاينة",
        ]),
        ClipText::PreviewExpand => pick(i18n, [
            "展开预览", "展開預覽", "Expand preview", "プレビューを展開",
            "미리보기 펼치기", "Vorschau ausklappen", "Déplier l'aperçu", "Expandir vista previa",
            "Espandi anteprima", "Expandir prévia", "Развернуть предпросмотр", "Rozwiń podgląd",
            "Önizlemeyi genişlet", "Mở rộng xem trước", "Buka pratinjau", "توسيع المعاينة",
        ]),
        ClipText::PreviewCollapse => pick(i18n, [
            "折叠预览", "收合預覽", "Collapse preview", "プレビューを折りたたむ",
            "미리보기 접기", "Vorschau einklappen", "Replier l'aperçu", "Contraer vista previa",
            "Comprimi anteprima", "Recolher prévia", "Свернуть предпросмотр", "Zwiń podgląd",
            "Önizlemeyi daralt", "Thu gọn xem trước", "Tutup pratinjau", "طي المعاينة",
        ]),
        ClipText::PreviewLoading => pick(i18n, [
            "正在加载预览…", "正在載入預覽…", "Loading preview…", "プレビューを読み込み中…",
            "미리보기 불러오는 중…", "Vorschau wird geladen…", "Chargement de l'aperçu…", "Cargando vista previa…",
            "Caricamento anteprima…", "Carregando prévia…", "Загрузка предпросмотра…", "Ładowanie podglądu…",
            "Önizleme yükleniyor…", "Đang tải xem trước…", "Memuat pratinjau…", "جارٍ تحميل المعاينة…",
        ]),
        ClipText::ActionPin => pick(i18n, [
            "置顶", "置頂", "Pin", "固定",
            "고정", "Anheften", "Épingler", "Fijar",
            "Fissa", "Fixar", "Закрепить", "Przypnij",
            "Sabitle", "Ghim", "Sematkan", "تثبيت",
        ]),
        ClipText::ActionUnpin => pick(i18n, [
            "取消置顶", "取消置頂", "Unpin", "固定解除",
            "고정 해제", "Lösen", "Détacher", "Desfijar",
            "Rimuovi", "Desafixar", "Открепить", "Odepnij",
            "Kaldır", "Bỏ ghim", "Lepas", "إلغاء التثبيت",
        ]),
        ClipText::ActionQueueAdd => pick(i18n, [
            "加入队列", "加入佇列", "Add to queue", "キューへ追加",
            "대기열 추가", "In Warteschlange", "Ajouter à la file", "Añadir a la cola",
            "Aggiungi alla coda", "Adicionar à fila", "В очередь", "Do kolejki",
            "Kuyruğa ekle", "Thêm hàng đợi", "Tambah antrean", "إضافة للقائمة",
        ]),
        ClipText::ActionQueueRemove => pick(i18n, [
            "移出队列", "移出佇列", "Remove from queue", "キューから削除",
            "대기열 제외", "Aus Warteschlange", "Retirer de la file", "Quitar de la cola",
            "Rimuovi dalla coda", "Remover da fila", "Из очереди", "Usuń z kolejki",
            "Kuyruktan çıkar", "Xóa khỏi hàng đợi", "Hapus antrean", "إزالة من القائمة",
        ]),
        ClipText::ActionRename => pick(i18n, [
            "重命名", "重新命名", "Rename", "名前変更",
            "이름 변경", "Umbenennen", "Renommer", "Renombrar",
            "Rinomina", "Renomear", "Переименовать", "Zmień nazwę",
            "Yeniden adlandır", "Đổi tên", "Ganti nama", "إعادة تسمية",
        ]),
        ClipText::ActionGroup => pick(i18n, [
            "分组", "分組", "Group", "グループ",
            "그룹", "Gruppe", "Groupe", "Grupo",
            "Gruppo", "Grupo", "Группа", "Grupa",
            "Grup", "Nhóm", "Grup", "مجموعة",
        ]),
        ClipText::TruncatedHint => pick(i18n, [
            "已截断长内容", "已截斷長內容", "Truncated preview", "一部のみ表示",
            "일부만 표시됨", "Gekürzte Vorschau", "Aperçu tronqué", "Vista truncada",
            "Anteprima troncata", "Prévia truncada", "Обрезано", "Skrócony podgląd",
            "Kısaltılmış önizleme", "Nội dung rút gọn", "Pratinjau dipotong", "معاينة مختصرة",
        ]),
    }
}

pub(super) fn format_queue_bar(count: usize, i18n: &I18nCatalog) -> String {
    pick(i18n, [
        "接力队列：{n} 条待粘贴", "接力佇列：{n} 筆待貼上", "Paste queue: {n} item(s)", "貼り付けキュー：{n} 件",
        "붙여넣기 대기열: {n}개", "Einfügewarteschlange: {n}", "File de collage : {n}", "Cola de pegado: {n}",
        "Coda di incolla: {n}", "Fila de colagem: {n}", "Очередь вставки: {n}", "Kolejka wklejania: {n}",
        "Yapıştırma kuyruğu: {n}", "Hàng đợi dán: {n} mục", "Antrean tempel: {n} item", "قائمة اللصق: {n} عناصر",
    ])
    .replace("{n}", &count.to_string())
}

pub(super) fn format_files_summary(first_name: &str, count: u32, i18n: &I18nCatalog) -> String {
    if count <= 1 {
        return first_name.to_string();
    }
    let rest = count.saturating_sub(1);
    pick(i18n, [
        "{name} 等 {n} 项", "{name} 等 {n} 項", "{name} +{r} more", "{name} 他 {r} 件",
        "{name} 외 {r}개", "{name} +{r} weitere", "{name} +{r} autres", "{name} y {r} más",
        "{name} +{r} altri", "{name} +{r} itens", "{name} и ещё {r}", "{name} +{r} więcej",
        "{name} +{r} öğe", "{name} và {r} mục khác", "{name} +{r} lainnya", "{name} و{r} أخرى",
    ])
    .replace("{name}", first_name)
    .replace("{n}", &count.to_string())
    .replace("{r}", &rest.to_string())
}

pub(super) fn format_file_count_badge(count: u32, i18n: &I18nCatalog) -> String {
    pick(i18n, [
        "{n} 项文件", "{n} 項檔案", "{n} items", "{n} 件",
        "{n}개 항목", "{n} Einträge", "{n} éléments", "{n} elementos",
        "{n} elementi", "{n} itens", "{n} файл.", "{n} elem.",
        "{n} öğe", "{n} mục", "{n} item", "{n} عناصر",
    ])
    .replace("{n}", &count.to_string())
}

pub(super) fn format_relative_age_i18n(unix_secs: i64, i18n: &I18nCatalog) -> String {
    let just_now = pick(i18n, [
        "刚刚", "剛剛", "Just now", "たった今",
        "방금", "Gerade eben", "À l'instant", "Ahora mismo",
        "Adesso", "Agora", "Только что", "Przed chwilą",
        "Az önce", "Vừa xong", "Baru saja", "الآن",
    ]);
    if unix_secs <= 0 {
        return just_now.to_string();
    }
    let now = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs() as i64)
        .unwrap_or(unix_secs);
    let diff = (now - unix_secs).max(0);
    if diff < 60 {
        just_now.to_string()
    } else if diff < 3600 {
        let m = diff / 60;
        pick(i18n, [
            "{n} 分钟前", "{n} 分鐘前", "{n}m ago", "{n}分前",
            "{n}분 전", "vor {n} Min.", "il y a {n} min", "hace {n} min",
            "{n} min fa", "há {n} min", "{n} мин назад", "{n} min temu",
            "{n} dk önce", "{n} phút trước", "{n} mnt lalu", "منذ {n} د",
        ])
        .replace("{n}", &m.to_string())
    } else if diff < 86_400 {
        let h = diff / 3600;
        pick(i18n, [
            "{n} 小时前", "{n} 小時前", "{n}h ago", "{n}時間前",
            "{n}시간 전", "vor {n} Std.", "il y a {n} h", "hace {n} h",
            "{n} h fa", "há {n} h", "{n} ч назад", "{n} godz. temu",
            "{n} sa önce", "{n} giờ trước", "{n} jam lalu", "منذ {n} س",
        ])
        .replace("{n}", &h.to_string())
    } else {
        let d = diff / 86_400;
        pick(i18n, [
            "{n} 天前", "{n} 天前", "{n}d ago", "{n}日前",
            "{n}일 전", "vor {n} T.", "il y a {n} j", "hace {n} d",
            "{n} g fa", "há {n} d", "{n} дн назад", "{n} dni temu",
            "{n} gün önce", "{n} ngày trước", "{n} hr lalu", "منذ {n} ي",
        ])
        .replace("{n}", &d.to_string())
    }
}

pub(super) fn feedback_for_label(label: &str, i18n: &I18nCatalog) -> Option<String> {
    let row = match label {
        "Paste" | "QueueNext" => [
            "已发送粘贴", "已送出貼上", "Pasted", "貼り付けました",
            "붙여넣기 완료", "Eingefügt", "Collé", "Pegado",
            "Incollato", "Colado", "Вставлено", "Wklejono",
            "Yapıştırıldı", "Đã dán", "Ditempel", "تم اللصق",
        ],
        "Pin" => [
            "置顶状态已更新", "置頂狀態已更新", "Pin updated", "固定状態を更新",
            "고정 상태 변경됨", "Anheften aktualisiert", "Épinglage mis à jour", "Fijado actualizado",
            "Fissaggio aggiornato", "Fixação atualizada", "Закрепление обновлено", "Przypięcie zaktualizowane",
            "Sabitleme güncellendi", "Đã cập nhật ghim", "Sematkan diperbarui", "تم تحديث التثبيت",
        ],
        "PasteQueue" | "QueueClear" => [
            "接力队列已更新", "接力佇列已更新", "Queue updated", "キューを更新",
            "대기열 업데이트됨", "Warteschlange aktualisiert", "File mise à jour", "Cola actualizada",
            "Coda aggiornata", "Fila atualizada", "Очередь обновлена", "Kolejka zaktualizowana",
            "Kuyruk güncellendi", "Đã cập nhật hàng đợi", "Antrean diperbarui", "تم تحديث القائمة",
        ],
        "Rename" | "Group" | "SaveRule" => [
            "已保存", "已儲存", "Saved", "保存しました",
            "저장됨", "Gespeichert", "Enregistré", "Guardado",
            "Salvato", "Salvo", "Сохранено", "Zapisano",
            "Kaydedildi", "Đã lưu", "Disimpan", "تم الحفظ",
        ],
        "RemoveRule" => [
            "已删除", "已刪除", "Deleted", "削除しました",
            "삭제됨", "Gelöscht", "Supprimé", "Eliminado",
            "Eliminato", "Excluído", "Удалено", "Usunięto",
            "Silindi", "Đã xóa", "Dihapus", "تم الحذف",
        ],
        "MonitorStart" | "MonitorStop" | "TextExpander" => [
            "开关已更新", "開關已更新", "Updated", "設定を更新",
            "설정 변경됨", "Aktualisiert", "Mis à jour", "Actualizado",
            "Aggiornato", "Atualizado", "Обновлено", "Zaktualizowano",
            "Güncellendi", "Đã cập nhật", "Diperbarui", "تم التحديث",
        ],
        _ => return None,
    };
    Some(pick(i18n, row).to_string())
}

pub(super) fn format_status(status: ClipboardStatus, i18n: &I18nCatalog) -> String {
    match status {
        ClipboardStatus::Idle => text(ClipText::FocusKept, i18n).to_string(),
        ClipboardStatus::Connecting => i18n.tr("clipboard.loading", "Loading..."),
        ClipboardStatus::LoadedHistory(n) => pick(i18n, [
            "已加载 {n} 条剪贴板记录", "已載入 {n} 筆剪貼簿記錄", "Loaded {n} clipboard entries", "{n} 件の履歴を読み込みました",
            "클립보드 항목 {n}개 로드됨", "{n} Zwischenablage-Einträge geladen", "{n} éléments chargés", "{n} elementos cargados",
            "{n} voci caricate", "{n} itens carregados", "Загружено записей: {n}", "Wczytano {n} wpisów",
            "{n} pano kaydı yüklendi", "Đã tải {n} mục lịch sử", "{n} item papan klip dimuat", "تم تحميل {n} من عناصر الحافظة",
        ])
        .replace("{n}", &n.to_string()),
        ClipboardStatus::LoadedRules(n, m) => pick(i18n, [
            "已加载 {n} 条短语 · {m} 项宏", "已載入 {n} 條短語 · {m} 項巨集", "Loaded {n} snippets · {m} macros", "{n} 件の定型文 · {m} マクロ",
            "문구 {n}개 · 매크로 {m}개 로드됨", "{n} Bausteine · {m} Makros", "{n} extraits · {m} macros", "{n} frases · {m} macros",
            "{n} frasi · {m} macro", "{n} trechos · {m} macros", "Фраз: {n} · макросов: {m}", "{n} reguł · {m} makr",
            "{n} kural · {m} makro", "{n} cụm từ · {m} macro", "{n} frasa · {m} makro", "تم تحميل {n} عبارة · {m} ماكرو",
        ])
        .replace("{n}", &n.to_string())
        .replace("{m}", &m.to_string()),
        ClipboardStatus::Pending => i18n.tr("common.loading", "Loading..."),
        ClipboardStatus::Completed => i18n.tr("common.done", "Done"),
        ClipboardStatus::ConfirmRemoveRule => pick(i18n, [
            "再次点击以确认删除该短语规则", "再次點擊以確認刪除該短語規則", "Click again to confirm rule deletion", "もう一度クリックしてルール削除を確定",
            "규칙 삭제를 확인하려면 다시 클릭하세요", "Erneut klicken zum Löschen der Regel", "Cliquez encore pour supprimer la règle", "Haz clic de nuevo para confirmar",
            "Fai clic di nuovo per confermare", "Clique novamente para confirmar", "Нажмите ещё раз для подтверждения", "Kliknij ponownie, aby usunąć",
            "Silmeyi onaylamak için tekrar tıklayın", "Nhấn lại để xác nhận xóa quy tắc", "Klik lagi untuk konfirmasi hapus", "انقر مرة أخرى لتأكيد حذف القاعدة",
        ])
        .to_string(),
        ClipboardStatus::NeedTrigger => i18n.tr("textExpander.errEmptyTrigger", "Enter a trigger keyword"),
        ClipboardStatus::ServiceOffline => pick(i18n, [
            "后台服务未连接，无法同步剪贴板", "背景服務未連線，無法同步剪貼簿", "Background service unavailable — unable to load clipboard", "バックグラウンドサービス未接続のため読み込めません",
            "백그라운드 서비스가 오프라인 상태입니다", "Hintergrunddienst nicht verbunden", "Service d'arrière-plan hors ligne", "Servicio en segundo plano sin conexión",
            "Servizio in background non connesso", "Serviço em segundo plano indisponível", "Фоновая служба недоступна", "Usługa w tle jest niedostępna",
            "Arka plan hizmeti çevrimdışı", "Dịch vụ nền đang ngoại tuyến", "Layanan latar belakang luring", "الخدمة الخلفية غير متصلة — تعذّر تحميل الحافظة",
        ])
        .to_string(),
        ClipboardStatus::HostBusy => pick(i18n, [
            "后台服务繁忙，请稍后重试", "背景服務忙碌，請稍後重試", "Background service is busy; try again", "サービスが混み合っています",
            "서비스가 사용 중입니다", "Dienst ausgelastet, bitte erneut versuchen", "Service occupé, veuillez réessayer", "Servicio ocupado, inténtalo de nuevo",
            "Servizio occupato, riprova", "Serviço ocupado, tente novamente", "Служба занята, повторите позже", "Usługa zajęta, spróbuj ponownie",
            "Hizmet meşgul, tekrar deneyin", "Dịch vụ đang bận, hãy thử lại", "Layanan sibuk, coba lagi", "الخدمة مشغولة، يرجى المحاولة لاحقاً",
        ])
        .to_string(),
        ClipboardStatus::ModuleDisabled => pick(i18n, [
            "剪贴板或短语模块未启用", "剪貼簿或短語模組未啟用", "Clipboard / Text Expander module is not enabled", "クリップボードまたは定型文モジュールが無効です",
            "클립보드 또는 텍스트 확장 모듈이 비활성화됨", "Zwischenablage- oder Textbausteinmodul inaktiv", "Module presse-papiers ou extraits désactivé", "Módulo de portapapeles o frases desactivado",
            "Modulo appunti o espansione testo non attivo", "Módulo de área de transferência não ativado", "Модуль буфера или автоподстановки выключен", "Moduł schowka lub fraz jest wyłączony",
            "Pano veya metin genişletici etkin değil", "Mô-đun bảng nhớ tạm hoặc mở rộng văn bản chưa bật", "Modul papan klip atau frasa belum aktif", "وحدة الحافظة أو موسّع النصوص غير مفعّلة",
        ])
        .to_string(),
        ClipboardStatus::QueryTooLong => pick(i18n, [
            "搜索内容最多 512 字节", "搜尋內容最多 512 位元組", "Search limit is 512 bytes", "検索は最大 512 バイトです",
            "검색어는 최대 512바이트입니다", "Suche auf 512 Byte begrenzt", "Recherche limitée à 512 octets", "Búsqueda limitada a 512 bytes",
            "Ricerca limitata a 512 byte", "Pesquisa limitada a 512 bytes", "Запрос до 512 байт", "Limit wyszukiwania to 512 bajtów",
            "Arama en fazla 512 bayt", "Tìm kiếm tối đa 512 byte", "Pencarian maksimal 512 bita", "حد البحث 512 بايت",
        ]).to_string(),
        ClipboardStatus::InvalidRequest => pick(i18n, [
            "请求参数无效，请检查输入", "請求參數無效，請檢查輸入", "Invalid input; check your entry", "入力内容を確認してください",
            "입력값이 올바르지 않습니다", "Ungültige Eingabe, bitte prüfen", "Entrée invalide, vérifiez la saisie", "Entrada no válida",
            "Input non valido", "Entrada inválida", "Неверные данные", "Nieprawidłowe dane",
            "Geçersiz giriş", "Dữ liệu không hợp lệ", "Input tidak valid", "مدخلات غير صالحة",
        ])
        .to_string(),
        ClipboardStatus::Unsupported => pick(i18n, [
            "当前版本不支持此操作", "目前版本不支援此操作", "Action is not supported", "この操作はサポートされていません",
            "이 작업은 지원되지 않습니다", "Diese Aktion wird nicht unterstützt", "Cette action n'est pas prise en charge", "Esta acción no es compatible",
            "Azione non supportata", "Ação não suportada", "Операция не поддерживается", "Ta operacja nie jest obsługiwana",
            "Bu işlem desteklenmiyor", "Thao tác này không được hỗ trợ", "Tindakan tidak didukung", "هذا الإجراء غير مدعوم",
        ])
        .to_string(),
        ClipboardStatus::ActionFailed => pick(i18n, [
            "操作未能完成，请重试", "操作未能完成，請重試", "Action failed; please retry", "操作に失敗しました",
            "작업을 완료하지 못했습니다", "Aktion fehlgeschlagen", "Échec de l'opération", "Error al completar la acción",
            "Operazione non riuscita", "Falha ao executar a ação", "Не удалось выполнить операцию", "Nie udało się wykonać akcji",
            "İşlem başarısız oldu", "Thao tác thất bại", "Tindakan gagal", "تعذّر إكمال الإجراء",
        ])
        .to_string(),
        ClipboardStatus::ReplyTimeout => pick(i18n, [
            "等待本地服务响应超时", "等待本地服務回應逾時", "Timed out waiting for local service", "ローカルサービスの応答がタイムアウトしました",
            "로컬 서비스 응답 시간이 초과되었습니다", "Zeitüberschreitung beim lokalen Dienst", "Délai d'attente du service local dépassé", "Tiempo de espera agotado",
            "Timeout risposta del servizio locale", "Tempo limite do serviço local esgotado", "Превышено время ожидания ответа службы", "Przekroczono czas oczekiwania usługi",
            "Yerel hizmet yanıt süresi doldu", "Hết thời gian chờ dịch vụ cục bộ", "Waktu tunggu layanan lokal habis", "انتهت مهلة انتظار الخدمة المحلية",
        ])
        .to_string(),
        ClipboardStatus::ReplyFailed => pick(i18n, [
            "读取本地剪贴板响应失败", "讀取本地剪貼簿回應失敗", "Failed to read local clipboard response", "クリップボード応答の読み込みに失敗しました",
            "로컬 클립보드 응답을 읽지 못했습니다", "Antwort der Zwischenablage konnte nicht gelesen werden", "Impossible de lire la réponse du presse-papiers", "No se pudo leer la respuesta local",
            "Impossibile leggere la risposta locale", "Falha ao ler a resposta local", "Не удалось прочитать ответ локальной службы", "Nie udało się odczytać odpowiedzi schowka",
            "Yerel pano yanıtı okunamadı", "Không thể đọc phản hồi bảng nhớ tạm", "Gagal membaca respons papan klip lokal", "تعذّرت قراءة استجابة الحافظة المحلية",
        ])
        .to_string(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::i18n::LOCALE_SPECS;

    #[test]
    fn clipboard_i18n_covers_all_16_locales_without_pipe_leaks() {
        for spec in LOCALE_SPECS {
            let cat = I18nCatalog::load(spec.code);
            let offline = format_status(ClipboardStatus::ServiceOffline, &cat);
            assert!(!offline.is_empty());
            assert!(!offline.contains(r"\\.\pipe\"));
            assert!(!offline.contains("os error"));
            assert!(!offline.contains("ACK"));
            if spec.code == "ar" {
                assert!(offline.chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)));
                assert!(text(ClipText::EmptyHistory, &cat).chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)));
            }
        }
    }
}
