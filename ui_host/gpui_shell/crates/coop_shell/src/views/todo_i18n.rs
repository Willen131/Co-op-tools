// Purpose: 16-locale localization and clean status formatting for the To Do auxiliary view.
// Entry: todo_text(), format_todo_status(), format_pack_summary(), TodoStatus, TodoKey.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/todo_i18n.rs (N-05 WRITE_LOCK).
// Ownership: Self-contained To Do string table complementing resources/i18n/locales/*.json.
// Thread: Pure read-only lookup functions safe on any thread.
// Failure: Unknown locale codes fall back to English; never exposes pipe paths or OS errors.

use std::io;

use crate::i18n::I18nCatalog;
use crate::kernel_ipc::KernelStatus;

use super::client::TodoSmartView;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(super) enum TodoStatus {
    Loading,
    Loaded(usize),
    Added,
    Updated,
    Deleted,
    ConfirmDelete,
    NeedTitle,
    NeedPackPath,
    PackChecked,
    ServiceOffline,
    HostBusy,
    ModuleDisabled,
    InvalidRequest,
    Unsupported,
    ActionFailed,
    ReplyTimeout,
    ReplyFailed,
}

impl TodoStatus {
    pub(super) fn is_ok(self) -> bool {
        matches!(
            self,
            Self::Loading
                | Self::Loaded(_)
                | Self::Added
                | Self::Updated
                | Self::Deleted
                | Self::ConfirmDelete
                | Self::PackChecked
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

pub(super) fn window_title(i18n: &I18nCatalog) -> String {
    let suffix = i18n.tr("coop.shell.todo", "Tasks & sync");
    format!("Co-op Tools · {suffix}")
}

pub(super) fn smart_view_label(view: TodoSmartView, i18n: &I18nCatalog) -> &'static str {
    match view {
        TodoSmartView::MyDay => pick(i18n, [
            "我的一天", "我的一天", "My Day", "今日の予定",
            "오늘 할 일", "Mein Tag", "Ma journée", "Mi día",
            "La mia giornata", "Meu Dia", "Мой день", "Mój dzień",
            "Günüm", "Ngày của tôi", "Hari Saya", "يومي",
        ]),
        TodoSmartView::Important => pick(i18n, [
            "重要", "重要", "Important", "重要",
            "중요", "Wichtig", "Important", "Importante",
            "Importanti", "Importante", "Важно", "Ważne",
            "Önemli", "Quan trọng", "Penting", "مهم",
        ]),
        TodoSmartView::Planned => pick(i18n, [
            "已计划", "已排程", "Planned", "計画済み",
            "계획된 일정", "Geplant", "Planifié", "Planeado",
            "Pianificate", "Planejado", "Запланировано", "Zaplanowane",
            "Planlanan", "Đã lên lịch", "Terjadwal", "مخطط لها",
        ]),
        TodoSmartView::Tasks => pick(i18n, [
            "任务箱", "工作箱", "Tasks", "タスク",
            "작업", "Aufgaben", "Tâches", "Tareas",
            "Attività", "Tarefas", "Задачи", "Zadania",
            "Görevler", "Nhiệm vụ", "Tugas", "المهام",
        ]),
        TodoSmartView::All => pick(i18n, [
            "全部任务", "全部工作", "All Tasks", "すべて",
            "모두", "Alle", "Toutes", "Todas",
            "Tutte", "Todas", "Все", "Wszystkie",
            "Tümü", "Tất cả", "Semua", "الكل",
        ]),
        TodoSmartView::Completed => pick(i18n, [
            "已完成", "已完成", "Completed", "完了済み",
            "완료됨", "Erledigt", "Terminées", "Completadas",
            "Completate", "Concluídas", "Завершённые", "Ukończone",
            "Tamamlanan", "Đã xong", "Selesai", "مكتملة",
        ]),
    }
}

#[derive(Debug, Clone, Copy)]
pub(super) enum TodoText {
    FilterOpen,
    AddTask,
    Reopen,
    DueNone,
    DueToday,
    DueTomorrow,
    DuePlus3d,
    OfflineSyncTitle,
    InspectBackup,
    InspectFile,
    CheckFolder,
    PackBanner,
    SearchPlaceholder,
    NewTaskPlaceholder,
    PackPathPlaceholder,
    LoadingTasks,
    EmptyTasks,
    NoMatches,
    ClearFilter,
    Retry,
    DuePrefix,
    StepsUnit,
    PackValid,
    PackInvalid,
}

pub(super) fn text(key: TodoText, i18n: &I18nCatalog) -> &'static str {
    match key {
        TodoText::FilterOpen => pick(i18n, [
            "未完成", "未完成", "Open", "未完了",
            "진행 중", "Offen", "Ouvertes", "Pendientes",
            "Aperte", "Abertas", "Открытые", "Otwarte",
            "Açık", "Chưa xong", "Aktif", "مفتوحة",
        ]),
        TodoText::AddTask => pick(i18n, [
            "添加任务", "新增工作", "Add Task", "タスクを追加",
            "작업 추가", "Hinzufügen", "Ajouter", "Añadir",
            "Aggiungi", "Adicionar", "Добавить", "Dodaj",
            "Ekle", "Thêm", "Tambah", "إضافة مهمة",
        ]),
        TodoText::Reopen => pick(i18n, [
            "重开", "重開", "Reopen", "再開",
            "다시 열기", "Wieder öffnen", "Rouvrir", "Reabrir",
            "Riapri", "Reabrir", "Открыть", "Otwórz",
            "Yeniden aç", "Mở lại", "Buka lagi", "إعادة فتح",
        ]),
        TodoText::DueNone => pick(i18n, [
            "无截止", "無截止", "No due", "期限なし",
            "기한 없음", "Kein Datum", "Sans date", "Sin fecha",
            "Senza scad.", "Sem prazo", "Без срока", "Bez terminu",
            "Tarih yok", "Không hạn", "Tanpa batas", "بلا موعد",
        ]),
        TodoText::DueToday => pick(i18n, [
            "今天", "今天", "Today", "今日",
            "오늘", "Heute", "Aujourd'hui", "Hoy",
            "Oggi", "Hoje", "Сегодня", "Dzisiaj",
            "Bugün", "Hôm nay", "Hari ini", "اليوم",
        ]),
        TodoText::DueTomorrow => pick(i18n, [
            "明天", "明天", "Tomorrow", "明日",
            "내일", "Morgen", "Demain", "Mañana",
            "Domani", "Amanhã", "Завтра", "Jutro",
            "Yarın", "Ngày mai", "Besok", "غداً",
        ]),
        TodoText::DuePlus3d => pick(i18n, [
            "+3天", "+3天", "+3d", "+3日",
            "+3일", "+3T", "+3j", "+3d",
            "+3g", "+3d", "+3д", "+3d",
            "+3g", "+3 ngày", "+3h", "+3 أيام",
        ]),
        TodoText::OfflineSyncTitle => pick(i18n, [
            "离线加密备份 (.ctpack)", "離線加密備份 (.ctpack)", "Offline Backup (.ctpack)", "オフライン同期 (.ctpack)",
            "오프라인 백업 (.ctpack)", "Offline-Backup (.ctpack)", "Sauvegarde (.ctpack)", "Copia local (.ctpack)",
            "Backup locale (.ctpack)", "Backup local (.ctpack)", "Офлайн-бэкап (.ctpack)", "Kopia lokalna (.ctpack)",
            "Yerel yedek (.ctpack)", "Sao lưu (.ctpack)", "Cadangan (.ctpack)", "نسخ احتياطي محلي (.ctpack)",
        ]),
        TodoText::InspectBackup => pick(i18n, [
            "校验 .ctpack 备份", "驗證 .ctpack 備份", "Inspect .ctpack", ".ctpack を検証",
            ".ctpack 검사", ".ctpack prüfen", "Vérifier .ctpack", "Verificar .ctpack",
            "Verifica .ctpack", "Verificar .ctpack", "Проверить .ctpack", "Sprawdź .ctpack",
            ".ctpack doğrula", "Kiểm tra .ctpack", "Periksa .ctpack", "فحص نسخة .ctpack",
        ]),
        TodoText::InspectFile => pick(i18n, [
            "校验文件", "驗證檔案", "Inspect File", "ファイル検証",
            "파일 검사", "Datei prüfen", "Vérifier fichier", "Verificar archivo",
            "Verifica file", "Verificar arquivo", "Проверить файл", "Sprawdź plik",
            "Dosyayı doğrula", "Kiểm tra tệp", "Periksa berkas", "فحص الملف",
        ]),
        TodoText::CheckFolder => pick(i18n, [
            "检查同步目录", "檢查同步目錄", "Check Folder", "フォルダ確認",
            "폴더 확인", "Ordner prüfen", "Vérifier dossier", "Revisar carpeta",
            "Controlla cartella", "Verificar pasta", "Проверить папку", "Sprawdź folder",
            "Klasörü kontrol et", "Kiểm tra thư mục", "Periksa folder", "فحص المجلد",
        ]),
        TodoText::PackBanner => pick(i18n, [
            "纯本地离线 AES-256-GCM 备份校验（不联网）",
            "純本地離線 AES-256-GCM 備份驗證（不聯網）",
            "Local offline AES-256-GCM backup check (no network)",
            "ローカル専用 AES-256-GCM バックアップ検証（通信なし）",
            "로컬 전용 AES-256-GCM 백업 검사 (네트워크 없음)",
            "Lokale Offline-AES-256-GCM-Prüfung (ohne Netzwerk)",
            "Vérification locale hors ligne AES-256-GCM (sans réseau)",
            "Verificación local sin conexión AES-256-GCM",
            "Verifica locale offline AES-256-GCM (senza rete)",
            "Verificação local offline AES-256-GCM (sem rede)",
            "Локальная офлайн-проверка AES-256-GCM (без сети)",
            "Lokalna weryfikacja offline AES-256-GCM (bez sieci)",
            "Yerel çevrimdışı AES-256-GCM doğrulama (ağ yok)",
            "Kiểm tra sao lưu ngoại tuyến AES-256-GCM (không mạng)",
            "Pemeriksaan cadangan luring AES-256-GCM (tanpa jaringan)",
            "فحص محلي دون اتصال بتشفير AES-256-GCM (بلا شبكة)",
        ]),
        TodoText::SearchPlaceholder => pick(i18n, [
            "搜索当前视图待办标题或备注...", "搜尋目前檢視的待辦標題或備註...", "Filter tasks in current view...", "現在のビュー内のタスクを検索...",
            "현재 보기의 작업 검색...", "Aufgaben in dieser Ansicht filtern...", "Filtrer les tâches de cette vue...", "Filtrar tareas en esta vista...",
            "Filtra attività nella vista corrente...", "Filtrar tarefas nesta visualização...", "Фильтр задач в текущем списке...", "Filtruj zadania w tym widoku...",
            "Bu görünümdeki görevleri filtrele...", "Lọc nhiệm vụ trong chế độ xem...", "Saring tugas di tampilan ini...", "تصفية المهام في العرض الحالي...",
        ]),
        TodoText::NewTaskPlaceholder => pick(i18n, [
            "输入新待办标题，按 Enter 写入本地数据库...", "輸入新待辦標題，按 Enter 寫入本地資料庫...", "Add a task and press Enter...", "新しいタスクを入力して Enter...",
            "새 작업을 입력하고 Enter 키를 누르세요...", "Neue Aufgabe eingeben und Enter drücken...", "Ajouter une tâche et appuyer sur Entrée...", "Escribe una tarea y pulsa Enter...",
            "Aggiungi un'attività e premi Invio...", "Adicione uma tarefa e pressione Enter...", "Введите задачу и нажмите Enter...", "Wpisz zadanie i naciśnij Enter...",
            "Görev yazın ve Enter'a basın...", "Nhập nhiệm vụ rồi nhấn Enter...", "Tambahkan tugas lalu tekan Enter...", "أضف مهمة واضغط Enter...",
        ]),
        TodoText::PackPathPlaceholder => pick(i18n, [
            "输入本地 .ctpack 备份文件或同步目录位置...", "輸入本地 .ctpack 備份檔案或同步目錄位置...", "Enter local .ctpack file or sync folder...", "ローカルの .ctpack ファイルまたはフォルダを入力...",
            "로컬 .ctpack 파일 또는 동기화 폴더 입력...", "Lokale .ctpack-Datei oder Synchronisationsordner...", "Chemin du fichier .ctpack ou dossier local...", "Archivo .ctpack o carpeta de sincronización...",
            "Percorso file .ctpack o cartella locale...", "Arquivo .ctpack ou pasta de sincronização...", "Локальный файл .ctpack или папка синхронизации...", "Lokalny plik .ctpack lub folder synchronizacji...",
            "Yerel .ctpack dosyası veya eşitleme klasörü...", "Tệp .ctpack hoặc thư mục đồng bộ cục bộ...", "Berkas .ctpack lokal atau folder sinkronisasi...", "أدخل مسار ملف .ctpack أو مجلد المزامنة...",
        ]),
        TodoText::LoadingTasks => pick(i18n, [
            "正在加载本地待办...", "正在載入本地待辦...", "Loading local tasks...", "ローカルタスクを読み込み中...",
            "로컬 작업 불러오는 중...", "Lokale Aufgaben werden geladen...", "Chargement des tâches locales...", "Cargando tareas locales...",
            "Caricamento attività locali...", "Carregando tarefas locais...", "Загрузка локальных задач...", "Wczytywanie lokalnych zadań...",
            "Yerel görevler yükleniyor...", "Đang tải nhiệm vụ cục bộ...", "Memuat tugas lokal...", "جارٍ تحميل المهام المحلية...",
        ]),
        TodoText::EmptyTasks => pick(i18n, [
            "当前视图暂无待办，可在上方快速添加", "目前檢視尚無待辦，可在上方快速新增", "No tasks in this view", "このビューにタスクはありません",
            "이 보기에 작업이 없습니다", "Keine Aufgaben in dieser Ansicht", "Aucune tâche dans cette vue", "No hay tareas en esta vista",
            "Nessuna attività in questa vista", "Nenhuma tarefa nesta visualização", "В этом списке нет задач", "Brak zadań w tym widoku",
            "Bu görünümde görev yok", "Không có nhiệm vụ trong mục này", "Belum ada tugas di tampilan ini", "لا توجد مهام في هذا العرض",
        ]),
        TodoText::NoMatches => pick(i18n, [
            "未找到匹配的待办任务", "找不到相符的待辦任務", "No matching tasks found", "一致するタスクが見つかりません",
            "일치하는 작업이 없습니다", "Keine passenden Aufgaben", "Aucune tâche correspondante", "No se encontraron tareas",
            "Nessuna attività trovata", "Nenhuma tarefa correspondente", "Совпадений не найдено", "Brak pasujących zadań",
            "Eşleşen görev bulunamadı", "Không tìm thấy nhiệm vụ phù hợp", "Tidak ada tugas yang cocok", "لا توجد مهام مطابقة",
        ]),
        TodoText::ClearFilter => pick(i18n, [
            "清除筛选", "清除篩選", "Clear Filter", "絞り込みを解除",
            "필터 지우기", "Filter leeren", "Effacer le filtre", "Limpiar filtro",
            "Cancella filtro", "Limpar filtro", "Сбросить фильтр", "Wyczyść filtr",
            "Filtreyi temizle", "Xóa bộ lọc", "Hapus filter", "مسح التصفية",
        ]),
        TodoText::Retry => pick(i18n, [
            "重试", "重試", "Retry", "再試行",
            "다시 시도", "Erneut versuchen", "Réessayer", "Reintentar",
            "Riprova", "Tentar novamente", "Повторить", "Ponów",
            "Tekrar dene", "Thử lại", "Coba lagi", "إعادة المحاولة",
        ]),
        TodoText::DuePrefix => pick(i18n, [
            "截止", "截止", "Due", "期限",
            "마감", "Fällig", "Échéance", "Vence",
            "Scadenza", "Prazo", "Срок", "Termin",
            "Bitiş", "Hạn", "Batas", "الموعد",
        ]),
        TodoText::StepsUnit => pick(i18n, [
            "步骤", "步驟", "steps", "ステップ",
            "단계", "Schritte", "étapes", "pasos",
            "passaggi", "etapas", "шаг.", "kroki",
            "adım", "bước", "langkah", "خطوات",
        ]),
        TodoText::PackValid => pick(i18n, [
            "备份校验通过", "備份驗證通過", "Backup verified", "バックアップ検証完了",
            "백업 확인됨", "Backup geprüft", "Sauvegarde vérifiée", "Copia verificada",
            "Backup verificato", "Backup verificado", "Резервная копия проверена", "Kopia zweryfikowana",
            "Yedek doğrulandı", "Đã xác minh bản sao lưu", "Cadangan terverifikasi", "تم التحقق من النسخة الاحتياطية",
        ]),
        TodoText::PackInvalid => pick(i18n, [
            "备份校验未通过", "備份驗證未通過", "Backup check failed", "バックアップ検証に失敗しました",
            "백업 검사 실패", "Backup-Prüfung fehlgeschlagen", "Échec de vérification", "Error al verificar la copia",
            "Verifica backup non riuscita", "Falha na verificação do backup", "Проверка копии не пройдена", "Błąd weryfikacji kopii",
            "Yedek doğrulama başarısız", "Xác minh sao lưu thất bại", "Pemeriksaan cadangan gagal", "فشل فحص النسخة الاحتياطية",
        ]),
    }
}

pub(super) fn format_status(status: TodoStatus, i18n: &I18nCatalog) -> String {
    match status {
        TodoStatus::Loading => text(TodoText::LoadingTasks, i18n).to_string(),
        TodoStatus::Loaded(n) => pick(i18n, [
            "已加载 {n} 项本地待办", "已載入 {n} 項本地待辦", "Loaded {n} local tasks", "{n} 件のローカルタスクを読み込みました",
            "로컬 작업 {n}개 로드됨", "{n} lokale Aufgaben geladen", "{n} tâches locales chargées", "{n} tareas locales cargadas",
            "{n} attività locali caricate", "{n} tarefas locais carregadas", "Загружено локальных задач: {n}", "Wczytano {n} lokalnych zadań",
            "{n} yerel görev yüklendi", "Đã tải {n} nhiệm vụ cục bộ", "{n} tugas lokal dimuat", "تم تحميل {n} من المهام المحلية",
        ])
        .replace("{n}", &n.to_string()),
        TodoStatus::Added => pick(i18n, [
            "已添加新待办", "已新增待辦", "Task added", "タスクを追加しました",
            "작업을 추가했습니다", "Aufgabe hinzugefügt", "Tâche ajoutée", "Tarea añadida",
            "Attività aggiunta", "Tarefa adicionada", "Задача добавлена", "Dodano zadanie",
            "Görev eklendi", "Đã thêm nhiệm vụ", "Tugas ditambahkan", "تمت إضافة المهمة",
        ])
        .to_string(),
        TodoStatus::Updated => pick(i18n, [
            "已更新任务状态", "已更新工作狀態", "Task status updated", "タスク状態を更新しました",
            "작업 상태를 업데이트했습니다", "Aufgabenstatus aktualisiert", "Statut de tâche mis à jour", "Estado de tarea actualizado",
            "Stato attività aggiornato", "Status da tarefa atualizado", "Статус задачи обновлён", "Zaktualizowano status zadania",
            "Görev durumu güncellendi", "Đã cập nhật trạng thái", "Status tugas diperbarui", "تم تحديث حالة المهمة",
        ])
        .to_string(),
        TodoStatus::Deleted => pick(i18n, [
            "已删除待办", "已刪除待辦", "Task deleted", "タスクを削除しました",
            "작업을 삭제했습니다", "Aufgabe gelöscht", "Tâche supprimée", "Tarea eliminada",
            "Attività eliminata", "Tarefa excluída", "Задача удалена", "Usunięto zadanie",
            "Görev silindi", "Đã xóa nhiệm vụ", "Tugas dihapus", "تم حذف المهمة",
        ])
        .to_string(),
        TodoStatus::ConfirmDelete => pick(i18n, [
            "再次点击以确认删除该待办", "再次點擊以確認刪除該待辦", "Click again to confirm deletion", "もう一度クリックして削除を確定",
            "삭제를 확인하려면 다시 클릭하세요", "Erneut klicken zum Bestätigen", "Cliquez encore pour confirmer", "Haz clic de nuevo para confirmar",
            "Fai clic di nuovo per confermare", "Clique novamente para confirmar", "Нажмите ещё раз для подтверждения", "Kliknij ponownie, aby potwierdzić",
            "Silmeyi onaylamak için tekrar tıklayın", "Nhấn lại để xác nhận xóa", "Klik lagi untuk konfirmasi hapus", "انقر مرة أخرى لتأكيد الحذف",
        ])
        .to_string(),
        TodoStatus::NeedTitle => pick(i18n, [
            "请输入待办标题", "請輸入待辦標題", "Enter a task title", "タスクのタイトルを入力してください",
            "작업 제목을 입력하세요", "Aufgabentitel eingeben", "Saisissez un titre de tâche", "Escribe un título para la tarea",
            "Inserisci un titolo attività", "Digite um título para a tarefa", "Введите название задачи", "Wpisz tytuł zadania",
            "Bir görev başlığı girin", "Vui lòng nhập tiêu đề nhiệm vụ", "Masukkan judul tugas", "يرجى إدخال عنوان المهمة",
        ])
        .to_string(),
        TodoStatus::NeedPackPath => pick(i18n, [
            "请先输入本地 .ctpack 备份或同步目录", "請先輸入本地 .ctpack 備份或同步目錄", "Enter a local .ctpack file or sync folder first", "ローカルの .ctpack ファイルまたは同期フォルダを入力してください",
            "먼저 로컬 .ctpack 파일이나 동기화 폴더를 입력하세요", "Bitte lokale .ctpack-Datei oder Ordner angeben", "Indiquez d'abord un fichier .ctpack ou un dossier", "Indica primero un archivo .ctpack o carpeta",
            "Inserisci prima un file .ctpack o una cartella", "Informe primeiro um arquivo .ctpack ou pasta", "Сначала укажите локальный .ctpack или папку", "Najpierw podaj lokalny plik .ctpack lub folder",
            "Önce yerel .ctpack dosyası veya klasör girin", "Nhập tệp .ctpack hoặc thư mục đồng bộ trước", "Masukkan berkas .ctpack atau folder terlebih dahulu", "أدخل ملف .ctpack أو مجلد المزامنة أولاً",
        ])
        .to_string(),
        TodoStatus::PackChecked => text(TodoText::PackValid, i18n).to_string(),
        TodoStatus::ServiceOffline => pick(i18n, [
            "后台服务未连接，无法同步待办", "背景服務未連線，無法同步待辦", "Background service unavailable — unable to load tasks", "バックグラウンドサービス未接続のため読み込めません",
            "백그라운드 서비스가 오프라인 상태입니다", "Hintergrunddienst nicht verbunden", "Service d'arrière-plan hors ligne", "Servicio en segundo plano sin conexión",
            "Servizio in background non connesso", "Serviço em segundo plano indisponível", "Фоновая служба недоступна", "Usługa w tle jest niedostępna",
            "Arka plan hizmeti çevrimdışı", "Dịch vụ nền đang ngoại tuyến", "Layanan latar belakang luring", "الخدمة الخلفية غير متصلة — تعذّر تحميل المهام",
        ])
        .to_string(),
        TodoStatus::HostBusy => pick(i18n, [
            "后台服务繁忙，请稍后重试", "背景服務忙碌，請稍後重試", "Background service is busy; try again", "サービスが混み合っています。再試行してください",
            "서비스가 사용 중입니다. 잠시 후 다시 시도하세요", "Dienst ausgelastet, bitte erneut versuchen", "Service occupé, veuillez réessayer", "Servicio ocupado, inténtalo de nuevo",
            "Servizio occupato, riprova", "Serviço ocupado, tente novamente", "Служба занята, повторите позже", "Usługa zajęta, spróbuj ponownie",
            "Hizmet meşgul, tekrar deneyin", "Dịch vụ đang bận, hãy thử lại", "Layanan sibuk, coba lagi", "الخدمة مشغولة، يرجى المحاولة مجدداً",
        ])
        .to_string(),
        TodoStatus::ModuleDisabled => pick(i18n, [
            "待办模块未启用", "待辦模組未啟用", "To Do module is not enabled", "To Do モジュールが無効です",
            "할 일 모듈이 비활성화되어 있습니다", "Aufgabenmodul ist nicht aktiviert", "Le module Tâches n'est pas activé", "El módulo de tareas no está activado",
            "Il modulo Attività non è attivo", "O módulo de tarefas não está ativo", "Модуль задач не включён", "Moduł zadań nie jest włączony",
            "Görev modülü etkin değil", "Mô-đun việc cần làm chưa bật", "Modul tugas belum diaktifkan", "وحدة المهام غير مفعّلة",
        ])
        .to_string(),
        TodoStatus::InvalidRequest => pick(i18n, [
            "请求参数无效，请检查输入", "請求參數無效，請檢查輸入", "Invalid input; check your entry", "入力内容を確認してください",
            "입력값이 올바르지 않습니다", "Ungültige Eingabe, bitte prüfen", "Entrée invalide, vérifiez la saisie", "Entrada no válida, revisa los datos",
            "Input non valido, controlla i dati", "Entrada inválida, verifique os dados", "Неверные данные, проверьте ввод", "Nieprawidłowe dane wejściowe",
            "Geçersiz giriş, lütfen kontrol edin", "Dữ liệu không hợp lệ, hãy kiểm tra lại", "Input tidak valid, periksa kembali", "مدخلات غير صالحة، يرجى التحقق",
        ])
        .to_string(),
        TodoStatus::Unsupported => pick(i18n, [
            "当前版本不支持此操作", "目前版本不支援此操作", "Action is not supported", "この操作はサポートされていません",
            "이 작업은 지원되지 않습니다", "Diese Aktion wird nicht unterstützt", "Cette action n'est pas prise en charge", "Esta acción no es compatible",
            "Azione non supportata", "Ação não suportada", "Операция не поддерживается", "Ta operacja nie jest obsługiwana",
            "Bu işlem desteklenmiyor", "Thao tác này không được hỗ trợ", "Tindakan tidak didukung", "هذا الإجراء غير مدعوم",
        ])
        .to_string(),
        TodoStatus::ActionFailed => pick(i18n, [
            "待办操作未能完成，请重试", "待辦操作未能完成，請重試", "Task action failed; please retry", "タスク操作に失敗しました",
            "작업 요청을 처리하지 못했습니다", "Aufgabenaktion fehlgeschlagen", "Échec de l'opération sur la tâche", "No se pudo completar la acción",
            "Operazione attività non riuscita", "Falha ao executar a ação", "Не удалось выполнить операцию", "Nie udało się wykonać akcji",
            "Görev işlemi başarısız oldu", "Thao tác nhiệm vụ thất bại", "Tindakan tugas gagal", "تعذّر إكمال إجراء المهمة",
        ])
        .to_string(),
        TodoStatus::ReplyTimeout => pick(i18n, [
            "等待本地服务响应超时", "等待本地服務回應逾時", "Timed out waiting for local service", "ローカルサービスの応答がタイムアウトしました",
            "로컬 서비스 응답 시간이 초과되었습니다", "Zeitüberschreitung beim lokalen Dienst", "Délai d'attente du service local dépassé", "Tiempo de espera agotado",
            "Timeout risposta del servizio locale", "Tempo limite do serviço local esgotado", "Превышено время ожидания ответа службы", "Przekroczono czas oczekiwania usługi",
            "Yerel hizmet yanıt süresi doldu", "Hết thời gian chờ dịch vụ cục bộ", "Waktu tunggu layanan lokal habis", "انتهت مهلة انتظار الخدمة المحلية",
        ])
        .to_string(),
        TodoStatus::ReplyFailed => pick(i18n, [
            "读取本地待办响应失败", "讀取本地待辦回應失敗", "Failed to read local task response", "ローカルタスクの応答読み込みに失敗しました",
            "로컬 작업 응답을 읽지 못했습니다", "Antwort des lokalen Dienstes konnte nicht gelesen werden", "Impossible de lire la réponse locale", "No se pudo leer la respuesta local",
            "Impossibile leggere la risposta locale", "Falha ao ler a resposta local", "Не удалось прочитать ответ локальной службы", "Nie udało się odczytać odpowiedzi lokalnej",
            "Yerel görev yanıtı okunamadı", "Không thể đọc phản hồi cục bộ", "Gagal membaca respons lokal", "تعذّرت قراءة استجابة المهام المحلية",
        ])
        .to_string(),
    }
}

pub(super) fn format_pack_summary(bytes: &[u8], i18n: &I18nCatalog) -> (bool, String) {
    let Ok(val) = serde_json::from_slice::<serde_json::Value>(bytes) else {
        return (false, format_status(TodoStatus::ReplyFailed, i18n));
    };
    let ok = val.get("ok").and_then(|v| v.as_bool()).unwrap_or(false);
    let head = if ok {
        text(TodoText::PackValid, i18n)
    } else {
        text(TodoText::PackInvalid, i18n)
    };
    let mut parts = vec![head.to_string()];
    if let Some(n) = val
        .get("tasks_total")
        .or_else(|| val.get("tasks"))
        .and_then(|v| v.as_u64())
    {
        parts.push(format!("{}: {n}", smart_view_label(TodoSmartView::Tasks, i18n)));
    }
    if let Some(n) = val
        .get("pack_count")
        .or_else(|| val.get("files"))
        .and_then(|v| v.as_u64())
    {
        parts.push(format!(".ctpack: {n}"));
    }
    (ok, parts.join(" · "))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::i18n::LOCALE_SPECS;

    #[test]
    fn todo_i18n_covers_all_16_locales_and_hides_protocols() {
        for spec in LOCALE_SPECS {
            let cat = I18nCatalog::load(spec.code);
            for view in TodoSmartView::ALL {
                let lbl = smart_view_label(view, &cat);
                assert!(!lbl.is_empty(), "empty smart view for {}", spec.code);
            }
            let offline = format_status(TodoStatus::ServiceOffline, &cat);
            assert!(!offline.contains(r"\\.\pipe\"));
            assert!(!offline.contains("os error"));
            assert!(!offline.contains("TodoList"));
            if spec.code == "ar" {
                assert!(offline.chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)));
                let my_day = smart_view_label(TodoSmartView::MyDay, &cat);
                assert!(my_day.chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)));
                assert!(window_title(&cat).chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)));
            }
            assert!(window_title(&cat).starts_with("Co-op Tools · "));
        }
    }
}
