// Purpose: Localized Gesture labels
// Entry: GestureText
// Layer: L4 private UI
// Thread: UI thread only
// Ownership: immutable strings
// License: GPL-3.0
#pragma once
#include <coop/ui_d2d/Acrylic.h>
#include <string_view>
#include <string>
namespace coop::window_gesture {
enum class GestureKey { Back, Forward, Maximize, Minimize, CloseTab, RestoreTab, Close, Pin, Opacity, Next, Previous, Reload, NewTab, Desktop, Tasks, Snip, Translate, Cut, All, Undo, Refresh, Manager, PrevTrack, NextTrack, Play, Mute, Script, Unknown, Hint, Count };
inline size_t GestureLanguage() noexcept {
    try {
        auto tag=ui_d2d::CurrentAppearance().language;
        for(auto& ch:tag) {
            if(ch=='_') ch='-';
            if(ch>='A' && ch<='Z') ch=static_cast<char>(ch+('a'-'A'));
        }
        const std::string_view lang(tag);
        if(lang.starts_with("zh-hant") || lang.starts_with("zh-tw") ||
           lang.starts_with("zh-hk") || lang.starts_with("zh-mo")) return 1;
        constexpr std::string_view ids[]={"zh","tw","en","ja","ko","ru","pt","es","de","fr","pl","tr","vi","it","id","ar"};
        for(size_t i=0;i<16;++i) if(lang.substr(0,lang.find('-'))==ids[i]) return i;
    } catch(...) {}
    return 2;
}
inline const wchar_t* GestureText(GestureKey key) noexcept {
    static constexpr const wchar_t* labels[][16]={
        {L"后退",L"上一頁",L"Back",L"戻る",L"뒤로",L"Назад",L"Voltar",L"Atrás",L"Zurück",L"Retour",L"Wstecz",L"Geri",L"Quay lại",L"Indietro",L"Kembali",L"رجوع"}, // Back
        {L"前进",L"下一頁",L"Forward",L"進む",L"앞으로",L"Вперёд",L"Avançar",L"Adelante",L"Vorwärts",L"Avancer",L"Dalej",L"İleri",L"Tiến",L"Avanti",L"Maju",L"تقدم"}, // Forward
        {L"最大化/还原",L"最大化/還原",L"Maximize/restore",L"最大化/元に戻す",L"최대화/복원",L"Развернуть/вернуть",L"Maximizar/restaurar",L"Maximizar/restaurar",L"Maximieren/Zurück",L"Agrandir/restaurer",L"Maksymalizuj/przywróć",L"Büyüt/geri yükle",L"Phóng to/khôi phục",L"Ingrandisci/ripristina",L"Perbesar/pulihkan",L"تكبير أو استعادة"}, // Maximize
        {L"最小化",L"最小化",L"Minimize",L"最小化",L"최소화",L"Свернуть",L"Minimizar",L"Minimizar",L"Minimieren",L"Réduire",L"Minimalizuj",L"Küçült",L"Thu nhỏ",L"Riduci",L"Perkecil",L"تصغير"}, // Minimize
        {L"关闭标签页",L"關閉分頁",L"Close tab",L"タブを閉じる",L"탭 닫기",L"Закрыть вкладку",L"Fechar guia",L"Cerrar pestaña",L"Tab schließen",L"Fermer l’onglet",L"Zamknij kartę",L"Sekmeyi kapat",L"Đóng thẻ",L"Chiudi scheda",L"Tutup tab",L"إغلاق التبويب"}, // CloseTab
        {L"恢复标签页",L"復原分頁",L"Reopen tab",L"タブを復元",L"탭 복원",L"Вернуть вкладку",L"Reabrir guia",L"Reabrir pestaña",L"Tab wieder öffnen",L"Rouvrir l’onglet",L"Przywróć kartę",L"Sekmeyi geri aç",L"Mở lại thẻ",L"Riapri scheda",L"Buka ulang tab",L"إعادة فتح التبويب"}, // RestoreTab
        {L"关闭窗口",L"關閉視窗",L"Close window",L"ウィンドウを閉じる",L"창 닫기",L"Закрыть окно",L"Fechar janela",L"Cerrar ventana",L"Fenster schließen",L"Fermer la fenêtre",L"Zamknij okno",L"Pencereyi kapat",L"Đóng cửa sổ",L"Chiudi finestra",L"Tutup jendela",L"إغلاق النافذة"}, // Close
        {L"切换置顶",L"切換置頂",L"Always on top",L"最前面に固定",L"항상 위에",L"Поверх окон",L"Sempre no topo",L"Siempre encima",L"Im Vordergrund",L"Toujours visible",L"Zawsze na wierzchu",L"Her zaman üstte",L"Luôn trên cùng",L"Sempre in primo piano",L"Selalu di atas",L"دائمًا في الأعلى"}, // Pin
        {L"透明度",L"透明度",L"Opacity",L"透明度",L"불투명도",L"Прозрачность",L"Opacidade",L"Opacidad",L"Deckkraft",L"Opacité",L"Krycie",L"Opaklık",L"Độ mờ",L"Opacità",L"Opasitas",L"العتامة"}, // Opacity
        {L"下一标签页",L"下一分頁",L"Next tab",L"次のタブ",L"다음 탭",L"Следующая вкладка",L"Próxima guia",L"Pestaña siguiente",L"Nächster Tab",L"Onglet suivant",L"Następna karta",L"Sonraki sekme",L"Thẻ sau",L"Scheda successiva",L"Tab berikut",L"التبويب التالي"}, // Next
        {L"上一标签页",L"上一分頁",L"Previous tab",L"前のタブ",L"이전 탭",L"Предыдущая вкладка",L"Guia anterior",L"Pestaña anterior",L"Voriger Tab",L"Onglet précédent",L"Poprzednia karta",L"Önceki sekme",L"Thẻ trước",L"Scheda precedente",L"Tab sebelumnya",L"التبويب السابق"}, // Previous
        {L"刷新",L"重新整理",L"Reload",L"再読み込み",L"새로 고침",L"Обновить",L"Recarregar",L"Recargar",L"Neu laden",L"Actualiser",L"Odśwież",L"Yenile",L"Tải lại",L"Ricarica",L"Muat ulang",L"تحديث"}, // Reload
        {L"新建标签页",L"新增分頁",L"New tab",L"新しいタブ",L"새 탭",L"Новая вкладка",L"Nova guia",L"Nueva pestaña",L"Neuer Tab",L"Nouvel onglet",L"Nowa karta",L"Yeni sekme",L"Thẻ mới",L"Nuova scheda",L"Tab baru",L"تبويب جديد"}, // NewTab
        {L"显示桌面",L"顯示桌面",L"Show desktop",L"デスクトップを表示",L"바탕 화면",L"Рабочий стол",L"Área de trabalho",L"Mostrar escritorio",L"Desktop anzeigen",L"Afficher le bureau",L"Pokaż pulpit",L"Masaüstü",L"Màn hình nền",L"Mostra desktop",L"Tampilkan desktop",L"سطح المكتب"}, // Desktop
        {L"任务视图",L"工作檢視",L"Task view",L"タスクビュー",L"작업 보기",L"Представление задач",L"Visão de tarefas",L"Vista de tareas",L"Taskansicht",L"Vue des tâches",L"Widok zadań",L"Görev görünümü",L"Chế độ xem tác vụ",L"Visualizzazione attività",L"Tampilan tugas",L"عرض المهام"}, // Tasks
        {L"截图",L"螢幕擷取",L"Screenshot",L"画面切り取り",L"화면 캡처",L"Снимок экрана",L"Captura de tela",L"Captura",L"Screenshot",L"Capture",L"Zrzut ekranu",L"Ekran görüntüsü",L"Chụp màn hình",L"Cattura",L"Tangkapan layar",L"لقطة شاشة"}, // Snip
        {L"翻译",L"翻譯",L"Translate",L"翻訳",L"번역",L"Перевести",L"Traduzir",L"Traducir",L"Übersetzen",L"Traduire",L"Tłumacz",L"Çevir",L"Dịch",L"Traduci",L"Terjemahkan",L"ترجمة"}, // Translate
        {L"剪切",L"剪下",L"Cut",L"切り取り",L"잘라내기",L"Вырезать",L"Recortar",L"Cortar",L"Ausschneiden",L"Couper",L"Wytnij",L"Kes",L"Cắt",L"Taglia",L"Potong",L"قص"}, // Cut
        {L"全选",L"全選",L"Select all",L"すべて選択",L"모두 선택",L"Выделить всё",L"Selecionar tudo",L"Seleccionar todo",L"Alle auswählen",L"Tout sélectionner",L"Zaznacz wszystko",L"Tümünü seç",L"Chọn tất cả",L"Seleziona tutto",L"Pilih semua",L"تحديد الكل"}, // All
        {L"撤销",L"復原",L"Undo",L"元に戻す",L"실행 취소",L"Отменить",L"Desfazer",L"Deshacer",L"Rückgängig",L"Annuler",L"Cofnij",L"Geri al",L"Hoàn tác",L"Annulla",L"Urungkan",L"تراجع"}, // Undo
        {L"强制刷新",L"強制重新整理",L"Force reload",L"強制再読み込み",L"강력 새로 고침",L"Обновить без кеша",L"Forçar recarga",L"Forzar recarga",L"Neu laden ohne Cache",L"Actualiser sans cache",L"Wymuś odświeżenie",L"Zorla yenile",L"Buộc tải lại",L"Forza ricarica",L"Muat ulang paksa",L"فرض التحديث"}, // Refresh
        {L"任务管理器",L"工作管理員",L"Task Manager",L"タスクマネージャー",L"작업 관리자",L"Диспетчер задач",L"Gerenciador de Tarefas",L"Administrador de tareas",L"Task-Manager",L"Gestionnaire des tâches",L"Menedżer zadań",L"Görev Yöneticisi",L"Trình quản lý tác vụ",L"Gestione attività",L"Pengelola Tugas",L"إدارة المهام"}, // Manager
        {L"上一曲",L"上一首",L"Previous track",L"前の曲",L"이전 곡",L"Предыдущий трек",L"Faixa anterior",L"Pista anterior",L"Voriger Titel",L"Piste précédente",L"Poprzedni utwór",L"Önceki parça",L"Bài trước",L"Brano precedente",L"Lagu sebelumnya",L"المقطع السابق"}, // PrevTrack
        {L"下一曲",L"下一首",L"Next track",L"次の曲",L"다음 곡",L"Следующий трек",L"Próxima faixa",L"Pista siguiente",L"Nächster Titel",L"Piste suivante",L"Następny utwór",L"Sonraki parça",L"Bài sau",L"Brano successivo",L"Lagu berikut",L"المقطع التالي"}, // NextTrack
        {L"播放/暂停",L"播放/暫停",L"Play/pause",L"再生/一時停止",L"재생/일시 정지",L"Пуск/пауза",L"Tocar/pausar",L"Reproducir/pausar",L"Start/Pause",L"Lecture/pause",L"Odtwórz/pauza",L"Oynat/duraklat",L"Phát/tạm dừng",L"Riproduci/pausa",L"Putar/jeda",L"تشغيل أو إيقاف مؤقت"}, // Play
        {L"静音",L"靜音",L"Mute",L"ミュート",L"음소거",L"Без звука",L"Silenciar",L"Silenciar",L"Stumm",L"Muet",L"Wycisz",L"Sessiz",L"Tắt tiếng",L"Silenzia",L"Bisukan",L"كتم"}, // Mute
        {L"脚本",L"指令碼",L"Script",L"スクリプト",L"스크립트",L"Сценарий",L"Script",L"Script",L"Skript",L"Script",L"Skrypt",L"Betik",L"Tập lệnh",L"Script",L"Skrip",L"نص برمجي"}, // Script
        {L"未匹配",L"無符合項目",L"No match",L"該当なし",L"일치 없음",L"Нет совпадений",L"Sem resultado",L"Sin coincidencias",L"Kein Treffer",L"Aucun résultat",L"Brak dopasowania",L"Eşleşme yok",L"Không khớp",L"Nessuna corrispondenza",L"Tidak cocok",L"لا تطابق"}, // Unknown
        {L"Ctrl 合并 · Shift + 滚轮切换布局 · 右键取消",L"Ctrl 合併 · Shift + 滾輪切換配置 · 右鍵取消",L"Ctrl to merge · Shift + wheel for layout · Right-click to cancel",L"Ctrl で結合 · Shift + ホイールで配置変更 · 右クリックで取消",L"Ctrl 병합 · Shift + 휠 레이아웃 변경 · 우클릭 취소",L"Ctrl объединяет · Shift + колесо меняет сетку · ПКМ отменяет",L"Ctrl mescla · Shift + roda muda o layout · Clique direito cancela",L"Ctrl combina · Mayús + rueda cambia el diseño · Clic derecho cancela",L"Strg verbindet · Umschalt + Rad ändert Layout · Rechtsklick bricht ab",L"Ctrl fusionne · Maj + molette change la disposition · Clic droit annule",L"Ctrl łączy · Shift + kółko zmienia układ · Prawy klik anuluje",L"Ctrl birleştirir · Shift + tekerlek düzeni değiştirir · Sağ tık iptal eder",L"Ctrl gộp vùng · Shift + cuộn đổi bố cục · Chuột phải hủy",L"Ctrl unisce · Maiusc + rotella cambia layout · Clic destro annulla",L"Ctrl gabung · Shift + roda ubah tata letak · Klik kanan batal",L"Ctrl للدمج · Shift والعجلة للتخطيط · النقر الأيمن للإلغاء"}, // Hint
    };
    static_assert(sizeof(labels)/sizeof(labels[0])==static_cast<size_t>(GestureKey::Count));
    return labels[static_cast<size_t>(key)][GestureLanguage()];
}
}
