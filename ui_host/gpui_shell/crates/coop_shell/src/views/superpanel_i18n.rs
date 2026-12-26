// Purpose: 16-locale localization and clean status formatting for the contextual SuperPanel view.
// Entry: context_label(), action_title(), action_subtitle(), format_status(), SuperPanelStatus.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/superpanel_i18n.rs (N-05 WRITE_LOCK).
// Ownership: Self-contained SuperPanel string table complementing resources/i18n/locales/*.json.
// Thread: Pure read-only lookup functions safe on any thread.
// Failure: Unknown locale codes fall back to English; never exposes pipe paths, ACK seqs, or OS errors.

use crate::i18n::I18nCatalog;
use crate::kernel_ipc::KernelStatus;

use super::model::{ContextContentKind, ForegroundContextKind, SuperPanelAction};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(super) enum SuperPanelStatus {
    Context,
    Pinned,
    Unpinned,
    PinSaveFailed,
    Running(&'static str),
    Launched(&'static str),
    ServiceOffline,
    HostBusy,
    ModuleDisabled,
    InvalidRequest,
    Unsupported,
    ActionFailed,
}

impl SuperPanelStatus {
    pub(super) fn is_ok(self) -> bool {
        matches!(
            self,
            Self::Context | Self::Pinned | Self::Unpinned | Self::Running(_) | Self::Launched(_)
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

/// Concise single-row context tab labels across all 16 locales.
pub(super) fn context_label(kind: ForegroundContextKind, i18n: &I18nCatalog) -> &'static str {
    match kind {
        ForegroundContextKind::General => pick(i18n, [
            "通用", "通用", "General", "全般",
            "일반", "Allgemein", "Général", "General",
            "Generale", "Geral", "Общее", "Ogólne",
            "Genel", "Chung", "Umum", "عام",
        ]),
        ForegroundContextKind::CodeEditor => pick(i18n, [
            "代码", "程式碼", "Code", "コード",
            "코드", "Code", "Code", "Código",
            "Codice", "Código", "Код", "Kod",
            "Kod", "Mã", "Kode", "برمجة",
        ]),
        ForegroundContextKind::Browser => pick(i18n, [
            "浏览器", "瀏覽器", "Browser", "ブラウザ",
            "브라우저", "Browser", "Navigateur", "Navegador",
            "Browser", "Navegador", "Браузер", "Przegl.",
            "Tarayıcı", "Trình duyệt", "Peramban", "متصفح",
        ]),
        ForegroundContextKind::FileExplorer => pick(i18n, [
            "文件", "檔案", "Files", "ファイル",
            "파일", "Dateien", "Fichiers", "Archivos",
            "File", "Arquivos", "Файлы", "Pliki",
            "Dosyalar", "Tệp", "Berkas", "ملفات",
        ]),
        ForegroundContextKind::DesignMedia => pick(i18n, [
            "设计", "設計", "Design", "デザイン",
            "디자인", "Design", "Design", "Diseño",
            "Design", "Design", "Дизайн", "Projekt",
            "Tasarım", "Thiết kế", "Desain", "تصميم",
        ]),
    }
}

pub(super) fn search_placeholder(i18n: &I18nCatalog) -> &'static str {
    pick(i18n, [
        "筛选动作，或按 1–9 / Alt+1–9 启动", "篩選動作，或按 1–9 / Alt+1–9 啟動", "Filter actions, or press 1–9 / Alt+1–9", "検索または 1–9 / Alt+1–9 で起動",
        "검색 또는 1–9 / Alt+1–9로 실행", "Filtern oder 1–9 / Alt+1–9 drücken", "Filtrer ou 1–9 / Alt+1–9", "Filtrar o pulsar 1–9 / Alt+1–9",
        "Filtra o premi 1–9 / Alt+1–9", "Filtrar ou 1–9 / Alt+1–9", "Фильтр или 1–9 / Alt+1–9", "Filtruj lub 1–9 / Alt+1–9",
        "Filtrele veya 1–9 / Alt+1–9", "Lọc hoặc nhấn 1–9 / Alt+1–9", "Saring atau 1–9 / Alt+1–9", "صفِّ أو اضغط 1–9 / Alt+1–9",
    ])
}

pub(super) fn content_kind_label(kind: ContextContentKind, i18n: &I18nCatalog) -> &'static str {
    match kind {
        ContextContentKind::Url => "URL",
        ContextContentKind::Json => "JSON",
        ContextContentKind::FilePath => pick(i18n, [
            "文件", "檔案", "File", "ファイル", "파일", "Datei", "Fichier", "Archivo",
            "File", "Arquivo", "Файл", "Plik", "Dosya", "Tệp", "Berkas", "ملف",
        ]),
        ContextContentKind::Code => pick(i18n, [
            "代码", "程式碼", "Code", "コード", "코드", "Code", "Code", "Código",
            "Codice", "Código", "Код", "Kod", "Kod", "Mã", "Kode", "شيفرة",
        ]),
        ContextContentKind::Image => pick(i18n, [
            "图片", "圖片", "Image", "画像", "이미지", "Bild", "Image", "Imagen",
            "Immagine", "Imagem", "Изобр.", "Obraz", "Görsel", "Ảnh", "Gambar", "صورة",
        ]),
        ContextContentKind::Text | ContextContentKind::None => pick(i18n, [
            "剪贴板", "剪貼簿", "Clipboard", "クリップボード", "클립보드", "Zwischenablage", "Presse-papiers", "Portapapeles",
            "Appunti", "Área transf.", "Буфер", "Schowek", "Pano", "Bảng tạm", "Papan klip", "الحافظة",
        ]),
    }
}

pub(super) fn preview_file_label(i18n: &I18nCatalog) -> &'static str {
    pick(i18n, [
        "预览", "預覽", "Preview", "プレビュー", "미리보기", "Vorschau", "Aperçu", "Vista previa",
        "Anteprima", "Visualizar", "Просмотр", "Podgląd", "Önizleme", "Xem nhanh", "Pratinjau", "معاينة",
    ])
}

pub(super) fn pinned_label(i18n: &I18nCatalog) -> &'static str {
    pick(i18n, [
        "已顶", "已頂", "Pinned", "固定済",
        "고정됨", "Fixiert", "Épinglé", "Fijado",
        "Fissato", "Fixado", "Закр.", "Przyp.",
        "Sabit", "Đã ghim", "Tersemat", "مثبّت",
    ])
}

pub(super) fn action_title(action: &SuperPanelAction, i18n: &I18nCatalog) -> String {
    match action.id {
        "snip" => i18n.tr("nav.capture", action.title_en),
        "ocr" => i18n.tr("general.trayFeatureOcr", action.title_en),
        "translate" => i18n.tr("coop.featured.translate", action.title_en),
        "clipboard" => i18n.tr("nav.clipboard", action.title_en),
        "clean_paste" => i18n.tr("superPanelPresets.cleanCopy", action.title_en),
        "clean_paste_json" => pick(i18n, [
            "美化 JSON 粘贴", "美化 JSON 貼上", "Format JSON Paste", "JSON 整形ペースト",
            "JSON 서식 붙여넣기", "JSON formatiert einfügen", "Coller JSON formaté", "Pegar JSON formateado",
            "Incolla JSON formattato", "Colar JSON formatado", "Форматировать JSON", "Wklej sformatowany JSON",
            "JSON Biçimli Yapıştır", "Dán JSON định dạng", "Tempel JSON Rapi", "لصق JSON منسّق",
        ])
        .to_string(),
        "color_picker" => i18n.tr("coop.tools.color_picker", action.title_en),
        "port_killer" => i18n.tr("coop.tools.port_process_killer", action.title_en),
        "pin" => i18n.tr("coop.shell.pin", action.title_en),
        "dialog_jump" => i18n.tr("nav.dialog_enhancer", action.title_en),
        "locksmith" => i18n.tr("nav.file_locksmith", action.title_en),
        "snap_halves" => i18n.tr("coop.shell.snap", action.title_en),
        "todo" => i18n.tr("tray.openTodo", action.title_en),
        "awake_dimmer" => i18n.tr("coop.tools.awake_night_dimmer", action.title_en),
        "audio_switch" => i18n.tr("coop.featured.switch_output", action.title_en),
        _ => action.title_en.to_string(),
    }
}

pub(super) fn action_subtitle(action: &SuperPanelAction, i18n: &I18nCatalog) -> String {
    match action.id {
        "snip" => i18n.tr("coop.descriptions.snip", action.subtitle_en),
        "ocr" => i18n.tr("coop.descriptions.ocr", action.subtitle_en),
        "translate" => i18n.tr("coop.descriptions.translate", action.subtitle_en),
        "clipboard" => i18n.tr("coop.descriptions.clipboard", action.subtitle_en),
        "clean_paste" => i18n.tr("superPanelPresets.cleanCopySub", action.subtitle_en),
        "clean_paste_json" => pick(i18n, [
            "校验并缩进剪贴板 JSON", "驗證並縮排剪貼簿 JSON", "Pretty-print clipboard JSON", "クリップボードの JSON を整形",
            "클립보드 JSON 검증 및 들여쓰기", "JSON aus Zwischenablage formatieren", "Formater le JSON du presse-papiers", "Formatear JSON del portapapeles",
            "Formatta JSON dagli appunti", "Formatar JSON da área de transferência", "Проверить и отформатировать JSON", "Formatuj JSON ze schowka",
            "Panodaki JSON verisini biçimlendir", "Định dạng JSON trong bảng nhớ tạm", "Rapikan JSON di papan klip", "تنسيق JSON من الحافظة",
        ])
        .to_string(),
        "color_picker" => i18n.tr("coop.descriptions.color_picker", action.subtitle_en),
        "port_killer" => i18n.tr("coop.descriptions.port_process_killer", action.subtitle_en),
        "pin" => i18n.tr("coop.descriptions.pin", action.subtitle_en),
        "dialog_jump" => i18n.tr("coop.descriptions.dialog_jump", action.subtitle_en),
        "locksmith" => i18n.tr("coop.descriptions.file_locksmith", action.subtitle_en),
        "snap_halves" => i18n.tr("coop.descriptions.snap_zones", action.subtitle_en),
        "todo" => i18n.tr("coop.descriptions.todo_sync", action.subtitle_en),
        "awake_dimmer" => i18n.tr("coop.descriptions.awake_night_dimmer", action.subtitle_en),
        "audio_switch" => pick(i18n, [
            "一键切换默认音频输出设备", "一鍵切換預設音訊輸出裝置", "Cycle default audio output", "既定の音声出力デバイスを切替",
            "기본 오디오 출력 장치 전환", "Standard-Audioausgabe wechseln", "Changer la sortie audio", "Cambiar salida de audio",
            "Cambia uscita audio predefinita", "Alternar saída de áudio", "Переключить устройство вывода", "Przełącz wyjście audio",
            "Varsayılan ses çıkışını değiştir", "Chuyển thiết bị phát âm thanh", "Ganti keluaran audio bawaan", "تبديل مخرج الصوت الافتراضي",
        ])
        .to_string(),
        _ => action.subtitle_en.to_string(),
    }
}

pub(super) fn empty_search_label(i18n: &I18nCatalog) -> &'static str {
    pick(i18n, [
        "未找到匹配的动作", "找不到相符的動作", "No matching actions found", "一致するアクションが見つかりません",
        "일치하는 작업이 없습니다", "Keine passenden Aktionen", "Aucune action correspondante", "No se encontraron acciones",
        "Nessuna azione trovata", "Nenhuma ação encontrada", "Подходящих действий не найдено", "Brak pasujących akcji",
        "Eşleşen eylem bulunamadı", "Không tìm thấy thao tác phù hợp", "Tidak ada tindakan yang cocok", "لا توجد إجراءات مطابقة",
    ])
}

pub(super) fn clear_filter_label(i18n: &I18nCatalog) -> &'static str {
    pick(i18n, [
        "清除筛选", "清除篩選", "Clear", "クリア",
        "지우기", "Leeren", "Effacer", "Limpiar",
        "Cancella", "Limpar", "Сбросить", "Wyczyść",
        "Temizle", "Xóa", "Hapus", "مسح",
    ])
}

pub(super) fn action_title_by_id(id: &str, i18n: &I18nCatalog) -> String {
    super::model::SUPERPANEL_CATALOG
        .iter()
        .find(|a| a.id == id)
        .map(|a| action_title(a, i18n))
        .unwrap_or_else(|| i18n.tr("tray.openSuperPanel", "Super Panel"))
}

pub(super) fn display_app_name(raw: &str) -> String {
    let base = raw.rsplit(['\\', '/']).next().unwrap_or(raw).trim();
    let stripped = base
        .strip_suffix(".exe")
        .or_else(|| base.strip_suffix(".EXE"))
        .unwrap_or(base);
    if stripped.is_empty() || stripped.eq_ignore_ascii_case("desktop") {
        String::new()
    } else {
        stripped.to_string()
    }
}

pub(super) fn format_status(
    status: SuperPanelStatus,
    active_ctx: ForegroundContextKind,
    app_name: &str,
    i18n: &I18nCatalog,
) -> String {
    match status {
        SuperPanelStatus::Context => {
            let ctx_lbl = context_label(active_ctx, i18n);
            let app = display_app_name(app_name);
            let prefix = pick(i18n, [
                "当前场景", "目前場景", "Context", "コンテキスト",
                "컨텍스트", "Kontext", "Contexte", "Contexto",
                "Contesto", "Contexto", "Контекст", "Kontekst",
                "Bağlam", "Ngữ cảnh", "Konteks", "السياق",
            ]);
            if app.is_empty() {
                format!("{prefix}: {ctx_lbl}")
            } else {
                format!("{prefix}: {ctx_lbl} · {app}")
            }
        }
        SuperPanelStatus::Pinned => pick(i18n, [
            "已置顶到超级面板", "已置頂到超級面板", "Pinned to Super Panel", "スーパーパネルに固定しました",
            "슈퍼 패널에 고정됨", "Im Super-Panel angeheftet", "Épinglé dans le Super panneau", "Fijado en el Super Panel",
            "Fissato nel Super Panel", "Fixado no Super Painel", "Закреплено на суперпанели", "Przypięto do Superpanelu",
            "Süper Panele sabitlendi", "Đã ghim vào Bảng nhanh", "Disematkan ke Panel Super", "تم التثبيت في اللوحة السريعة",
        ])
        .to_string(),
        SuperPanelStatus::Unpinned => pick(i18n, [
            "已取消置顶", "已取消置頂", "Unpinned from Super Panel", "固定を解除しました",
            "고정 해제됨", "Anheftung aufgehoben", "Détaché du Super panneau", "Desfijado del Super Panel",
            "Rimosso dai fissati", "Desafixado do Super Painel", "Откреплено от суперпанели", "Odpięto z Superpanelu",
            "Sabitleme kaldırıldı", "Đã bỏ ghim", "Sematkan dilepas", "تم إلغاء التثبيت",
        ])
        .to_string(),
        SuperPanelStatus::PinSaveFailed => i18n.tr("common.saveFailed", "Save failed"),
        SuperPanelStatus::Running(id) => {
            let title = action_title_by_id(id, i18n);
            format!("{title} · {}", i18n.tr("common.loading", "Loading..."))
        }
        SuperPanelStatus::Launched(id) => {
            let title = action_title_by_id(id, i18n);
            format!("{title} · {}", i18n.tr("common.done", "Done"))
        }
        SuperPanelStatus::ServiceOffline => pick(i18n, [
            "后台服务未连接，无法执行动作", "背景服務未連線，無法執行動作", "Background service unavailable — unable to run action", "バックグラウンドサービス未接続のため実行できません",
            "백그라운드 서비스가 오프라인 상태입니다", "Hintergrunddienst nicht verbunden", "Service d'arrière-plan hors ligne", "Servicio en segundo plano sin conexión",
            "Servizio in background non connesso", "Serviço em segundo plano indisponível", "Фоновая служба недоступна", "Usługa w tle jest niedostępna",
            "Arka plan hizmeti çevrimdışı", "Dịch vụ nền đang ngoại tuyến", "Layanan latar belakang luring", "الخدمة الخلفية غير متصلة — تعذّر تنفيذ الإجراء",
        ])
        .to_string(),
        SuperPanelStatus::HostBusy => pick(i18n, [
            "后台服务繁忙，请稍后重试", "背景服務忙碌，請稍後重試", "Background service is busy; try again", "サービスが混み合っています",
            "서비스가 사용 중입니다", "Dienst ausgelastet, bitte erneut versuchen", "Service occupé, veuillez réessayer", "Servicio ocupado, inténtalo de nuevo",
            "Servizio occupato, riprova", "Serviço ocupado, tente novamente", "Служба занята, повторите позже", "Usługa zajęta, spróbuj ponownie",
            "Hizmet meşgul, tekrar deneyin", "Dịch vụ đang bận, hãy thử lại", "Layanan sibuk, coba lagi", "الخدمة مشغولة، يرجى المحاولة لاحقاً",
        ])
        .to_string(),
        SuperPanelStatus::ModuleDisabled => pick(i18n, [
            "对应功能模块未启用", "對應功能模組未啟用", "Tool module is not enabled", "この機能モジュールは無効です",
            "해당 기능 모듈이 비활성화됨", "Modul ist nicht aktiviert", "Module non activé", "El módulo no está activado",
            "Modulo non attivo", "Módulo não ativado", "Модуль не включён", "Moduł nie jest włączony",
            "Modül etkin değil", "Mô-đun chưa được bật", "Modul belum diaktifkan", "وحدة الأداة غير مفعّلة",
        ])
        .to_string(),
        SuperPanelStatus::InvalidRequest => pick(i18n, [
            "请求参数无效", "請求參數無效", "Invalid request parameters", "無効なリクエストです",
            "잘못된 요청입니다", "Ungültige Anfrage", "Requête invalide", "Solicitud no válida",
            "Richiesta non valida", "Solicitação inválida", "Неверный запрос", "Nieprawidłowe żądanie",
            "Geçersiz istek", "Yêu cầu không hợp lệ", "Permintaan tidak valid", "طلب غير صالح",
        ])
        .to_string(),
        SuperPanelStatus::Unsupported => pick(i18n, [
            "当前版本不支持此操作", "目前版本不支援此操作", "Action is not supported", "この操作はサポートされていません",
            "이 작업은 지원되지 않습니다", "Aktion wird nicht unterstützt", "Action non prise en charge", "Acción no compatible",
            "Azione non supportata", "Ação não suportada", "Операция не поддерживается", "Operacja nieobsługiwana",
            "İşlem desteklenmiyor", "Thao tác không được hỗ trợ", "Tindakan tidak didukung", "هذا الإجراء غير مدعوم",
        ])
        .to_string(),
        SuperPanelStatus::ActionFailed => pick(i18n, [
            "动作未能完成，请重试", "動作未能完成，請重試", "Action failed; please retry", "アクションの実行に失敗しました",
            "작업을 실행하지 못했습니다", "Aktion fehlgeschlagen", "Échec de l'action", "Error al ejecutar la acción",
            "Azione non riuscita", "Falha ao executar a ação", "Не удалось выполнить действие", "Nie udało się wykonać akcji",
            "Eylem başarısız oldu", "Thực thi thất bại", "Tindakan gagal", "تعذّر تنفيذ الإجراء",
        ])
        .to_string(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::i18n::LOCALE_SPECS;
    use crate::views::superpanel::model::SUPERPANEL_CATALOG;

    #[test]
    fn superpanel_i18n_and_icons_are_clean_for_all_16_locales() {
        for spec in LOCALE_SPECS {
            let cat = I18nCatalog::load(spec.code);
            let offline = format_status(
                SuperPanelStatus::ServiceOffline,
                ForegroundContextKind::Browser,
                "msedge.exe",
                &cat,
            );
            assert!(!offline.contains(r"\\.\pipe\"));
            assert!(!offline.contains("ACK"));
            if spec.code == "ar" {
                assert!(offline.chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)));
                let ctx_lbl = context_label(ForegroundContextKind::Browser, &cat);
                assert!(ctx_lbl.chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)));
            }
        }
        let clean = SUPERPANEL_CATALOG.iter().find(|a| a.id == "clean_paste").unwrap();
        let json = SUPERPANEL_CATALOG.iter().find(|a| a.id == "clean_paste_json").unwrap();
        assert_eq!(clean.icon_slug(), "tool-clean-paste");
        assert_eq!(json.icon_slug(), "tool-phrase");
    }
}
