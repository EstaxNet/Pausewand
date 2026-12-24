// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "core/i18n.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <format>
#include <map>
#include <shared_mutex>
#include <unordered_map>

namespace xm {
namespace {

constexpr Language kLanguages[] = {
    {"en", "English"}, {"fr", "Français"}, {"de", "Deutsch"}, {"es", "Español"}, {"it", "Italiano"},
    {"pl", "Polski"},  {"ru", "Русский"},  {"ja", "日本語"},  {"ko", "한국어"},  {"zh", "简体中文"},
};

// One English text and its translations, in the order of kLanguages; a null English entry shows the key itself,
// a null translation falls back to English.
struct Entry {
    const char* key;
    std::array<const char*, 10> text;
};

// The menu's own texts and those of its kits' generic features (pages, the field of view, the free camera...), every one
// said by the menu's code. A game's texts (its rows, their descriptions, its groups and kinds) are in its own .lang, even
// when several games say the same: each game carries all of its own.
// clang-format off
const Entry kTable[] = {
    // ---- The frame
    {"MODS FOR SOLO GAMES", {nullptr, "MODS POUR JEUX SOLO", "MODS FÜR EINZELSPIELERSPIELE", "MODS PARA JUEGOS DE UN JUGADOR", "MOD PER GIOCHI IN SINGOLO", "MODY DO GIER JEDNOOSOBOWYCH", "МОДЫ ДЛЯ ОДИНОЧНЫХ ИГР", "シングルプレイ用MOD", "싱글 플레이 게임용 모드", "单人游戏模组"}},
    {"Modules: {}", {nullptr, "Modules : {}", "Module: {}", "Módulos: {}", "Moduli: {}", "Moduły: {}", "Модули: {}", "モジュール: {}", "모듈: {}", "模块：{}"}},
    {"{} to close", {nullptr, "{} pour fermer", "{} zum Schließen", "{} para cerrar", "{} per chiudere", "{}, aby zamknąć", "{} — закрыть", "{}で閉じる", "{} 키로 닫기", "按 {} 关闭"}},
    {"Insert to close", {nullptr, "Inser pour fermer", "Einfg zum Schließen", "Insert para cerrar", "Ins per chiudere", "Insert, aby zamknąć", "Insert — закрыть", "Insertで閉じる", "Insert로 닫기", "按 Insert 关闭"}},
    {"Opens with Enter", {nullptr, "S'ouvre avec Entrée", "Mit Eingabe öffnen", "Se abre con Intro", "Si apre con Invio", "Otwórz klawiszem Enter", "Открывается клавишей Enter", "Enterで開く", "Enter로 열기", "按 Enter 打开"}},
    {"Nothing here yet", {nullptr, "Rien ici pour l'instant", "Hier ist noch nichts", "Aún no hay nada aquí", "Ancora niente qui", "Na razie nic tu nie ma", "Здесь пока пусто", "まだ何もありません", "아직 아무것도 없습니다", "这里还没有内容"}},
    {"Switch", {nullptr, "Interrupteur", "Schalter", "Interruptor", "Interruttore", "Przełącznik", "Переключатель", "スイッチ", "스위치", "开关"}},
    {"Slider", {nullptr, "Curseur", "Regler", "Control deslizante", "Cursore", "Suwak", "Ползунок", "スライダー", "슬라이더", "滑块"}},
    {"Choice", {nullptr, "Choix", "Auswahl", "Opción", "Scelta", "Wybór", "Выбор", "選択", "선택", "选项"}},
    {"Action", {nullptr, "Action", "Aktion", "Acción", "Azione", "Akcja", "Действие", "アクション", "동작", "操作"}},
    {"Page", {nullptr, "Page", "Seite", "Página", "Pagina", "Strona", "Страница", "ページ", "페이지", "页面"}},
    {"ON", {nullptr, "ACTIVÉ", "AN", "ACTIVADO", "ATTIVO", "WŁ.", "ВКЛ.", "オン", "켜짐", "开"}},
    {"OFF", {nullptr, "DÉSACTIVÉ", "AUS", "DESACTIVADO", "DISATTIVO", "WYŁ.", "ВЫКЛ.", "オフ", "꺼짐", "关"}},
    {"ACTION", {nullptr, "ACTION", "AKTION", "ACCIÓN", "AZIONE", "AKCJA", "ДЕЙСТВИЕ", "アクション", "동작", "操作"}},
    {"PAGE", {nullptr, "PAGE", "SEITE", "PÁGINA", "PAGINA", "STRONA", "СТРАНИЦА", "ページ", "페이지", "页面"}},
    {"Enter switches it on or off.", {nullptr, "Entrée l'active ou le désactive.", "Eingabe schaltet ein oder aus.", "Intro lo activa o desactiva.", "Invio lo attiva o disattiva.", "Enter włącza lub wyłącza.", "Enter включает или выключает.", "Enterでオン/オフを切り替えます。", "Enter로 켜고 끕니다.", "按 Enter 开启或关闭。"}},
    {"Left and right change the value.", {nullptr, "Gauche et droite changent la valeur.", "Links und rechts ändern den Wert.", "Izquierda y derecha cambian el valor.", "Sinistra e destra cambiano il valore.", "Lewo i prawo zmieniają wartość.", "Влево и вправо меняют значение.", "左右で値を変更します。", "왼쪽과 오른쪽으로 값을 바꿉니다.", "左右键调整数值。"}},
    {"Left and right pick an option.", {nullptr, "Gauche et droite choisissent une option.", "Links und rechts wählen eine Option.", "Izquierda y derecha eligen una opción.", "Sinistra e destra scelgono un'opzione.", "Lewo i prawo wybierają opcję.", "Влево и вправо выбирают вариант.", "左右で選択肢を選びます。", "왼쪽과 오른쪽으로 옵션을 고릅니다.", "左右键选择选项。"}},
    {"Enter runs it.", {nullptr, "Entrée le lance.", "Eingabe führt es aus.", "Intro lo ejecuta.", "Invio lo esegue.", "Enter uruchamia.", "Enter запускает.", "Enterで実行します。", "Enter로 실행합니다.", "按 Enter 执行。"}},
    {"Enter or left closes it.", {nullptr, "Entrée ou gauche la ferme.", "Eingabe oder links schließt es.", "Intro o izquierda lo cierra.", "Invio o sinistra lo chiude.", "Enter lub lewo zamyka.", "Enter или влево закрывает.", "Enterまたは左で閉じます。", "Enter 또는 왼쪽으로 닫습니다.", "按 Enter 或左键关闭。"}},
    {"Section", {nullptr, "Section", "Abschnitt", "Sección", "Sezione", "Sekcja", "Раздел", "セクション", "섹션", "分区"}},
    {"1 option", {nullptr, "1 option", "1 Option", "1 opción", "1 opzione", "1 opcja", "1 опция", "1 個のオプション", "옵션 1개", "1 个选项"}},
    {"{} options", {nullptr, "{} options", "{} Optionen", "{} opciones", "{} opzioni", "Opcje: {}", "Опций: {}", "{} 個のオプション", "옵션 {}개", "{} 个选项"}},
    {"Enter or right opens it.", {nullptr, "Entrée ou droite l'ouvre.", "Eingabe oder rechts öffnet es.", "Intro o derecha lo abre.", "Invio o destra lo apre.", "Enter lub prawo otwiera.", "Enter или вправо открывает.", "Enterまたは右で開きます。", "Enter 또는 오른쪽으로 엽니다.", "按 Enter 或右键打开。"}},
    {"CONTROLS", {nullptr, "COMMANDES", "STEUERUNG", "CONTROLES", "COMANDI", "STEROWANIE", "УПРАВЛЕНИЕ", "操作", "조작", "操作"}},
    {"Select", {nullptr, "Choisir", "Wählen", "Elegir", "Scegli", "Wybierz", "Выбрать", "決定", "선택", "选择"}},
    {"Back", {nullptr, "Retour", "Zurück", "Volver", "Indietro", "Wróć", "Назад", "戻る", "뒤로", "返回"}},
    {"Move", {nullptr, "Se déplacer", "Bewegen", "Moverse", "Muoviti", "Poruszanie", "Перемещение", "移動", "이동", "移动"}},
    {"Adjust", {nullptr, "Régler", "Einstellen", "Ajustar", "Regola", "Dostosuj", "Настроить", "調整", "조정", "调整"}},
    {"Enter", {nullptr, "Entrée", "Eingabe", "Intro", "Invio", nullptr, nullptr, nullptr, nullptr, nullptr}},
    {"Esc", {nullptr, "Échap", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr}},
    {"Up / Down", {nullptr, "Haut / Bas", "Hoch / Runter", "Arriba / Abajo", "Su / Giù", "Góra / Dół", "Вверх / Вниз", "上 / 下", "위 / 아래", "上 / 下"}},
    {"Left / Right", {nullptr, "Gauche / Droite", "Links / Rechts", "Izquierda / Derecha", "Sinistra / Destra", "Lewo / Prawo", "Влево / Вправо", "左 / 右", "왼쪽 / 오른쪽", "左 / 右"}},
    {"Space", {nullptr, "Espace", "Leertaste", "Espacio", "Spazio", "Spacja", "Пробел", "スペース", "스페이스", "空格"}},
    {"Backspace", {nullptr, "Retour arrière", "Rücktaste", "Retroceso", nullptr, nullptr, nullptr, nullptr, "백스페이스", "退格"}},
    {"Del", {nullptr, "Suppr", "Entf", "Supr", "Canc", nullptr, nullptr, nullptr, nullptr, nullptr}},
    {"Delete", {nullptr, "Suppr", "Entf", "Supr", "Canc", nullptr, nullptr, nullptr, nullptr, nullptr}},
    {"Insert", {nullptr, "Inser", "Einfg", nullptr, "Ins", nullptr, nullptr, nullptr, nullptr, nullptr}},
    {"Arrows", {nullptr, "Flèches", "Pfeiltasten", "Flechas", "Frecce", "Strzałki", "Стрелки", "矢印キー", "방향키", "方向键"}},
    {"ACTIVITY", {nullptr, "ACTIVITÉ", "AKTIVITÄT", "ACTIVIDAD", "ATTIVITÀ", "AKTYWNOŚĆ", "АКТИВНОСТЬ", "アクティビティ", "활동", "动态"}},
    {"Nothing yet", {nullptr, "Rien pour l'instant", "Noch nichts", "Nada todavía", "Ancora niente", "Na razie nic", "Пока ничего", "まだありません", "아직 없음", "暂无"}},
    {"Game detected:", {nullptr, "Jeu détecté :", "Erkanntes Spiel:", "Juego detectado:", "Gioco rilevato:", "Wykryta gra:", "Обнаружена игра:", "検出されたゲーム:", "감지된 게임:", "检测到的游戏："}},
    {"unknown", {nullptr, "inconnu", "unbekannt", "desconocido", "sconosciuto", "nieznana", "неизвестно", "不明", "알 수 없음", "未知"}},
    {"Menu:", {nullptr, "Menu :", "Menü:", "Menú:", "Menu:", "Menu:", "Меню:", "メニュー:", "메뉴:", "菜单："}},
    {"active", {nullptr, "actif", "aktiv", "activo", "attivo", "aktywne", "активно", "有効", "활성", "已启用"}},
    // ---- Item grids
    {"Type to search", {nullptr, "Tapez pour chercher", "Zum Suchen tippen", "Escribe para buscar", "Digita per cercare", "Pisz, aby szukać", "Введите для поиска", "入力して検索", "입력하여 검색", "输入以搜索"}},
    {"Tab / Shift+Tab: change group", {nullptr, "Tab / Maj+Tab : changer de catégorie", "Tab / Umschalt+Tab: Kategorie wechseln", "Tab / Mayús+Tab: cambiar de categoría", "Tab / Maiusc+Tab: cambia categoria", "Tab / Shift+Tab: zmień kategorię", "Tab / Shift+Tab: сменить категорию", "Tab / Shift+Tab: カテゴリー切替", "Tab / Shift+Tab: 분류 변경", "Tab / Shift+Tab：切换分类"}},
    {"Items: {}", {nullptr, "Objets : {}", "Gegenstände: {}", "Objetos: {}", "Oggetti: {}", "Przedmioty: {}", "Предметы: {}", "アイテム: {}", "아이템: {}", "物品：{}"}},
    {"Checked: {}", {nullptr, "Cochés : {}", "Markiert: {}", "Marcados: {}", "Selezionati: {}", "Zaznaczone: {}", "Отмечено: {}", "選択中: {}", "선택됨: {}", "已勾选：{}"}},
    {"Nothing matches", {nullptr, "Aucun résultat", "Keine Treffer", "Sin resultados", "Nessun risultato", "Brak wyników", "Ничего не найдено", "該当なし", "결과 없음", "无匹配结果"}},
    {"QUANTITY", {nullptr, "QUANTITÉ", "MENGE", "CANTIDAD", "QUANTITÀ", "ILOŚĆ", "КОЛИЧЕСТВО", "数量", "수량", "数量"}},
    {"KEPT BY THE GAME", {nullptr, "GARDÉ PAR LE JEU", "VOM SPIEL GESCHÜTZT", "PROTEGIDO POR EL JUEGO", "PROTETTO DAL GIOCO", "CHRONIONE PRZEZ GRĘ", "ЗАЩИЩЕНО ИГРОЙ", "ゲームが保護", "게임에서 보호됨", "受游戏保护"}},
    {"NOTHING SELECTED", {nullptr, "RIEN DE SÉLECTIONNÉ", "NICHTS AUSGEWÄHLT", "NADA SELECCIONADO", "NIENTE SELEZIONATO", "NIC NIE WYBRANO", "НИЧЕГО НЕ ВЫБРАНО", "未選択", "선택 없음", "未选择"}},
    {"CHECKED: {}", {nullptr, "COCHÉS : {}", "MARKIERT: {}", "MARCADOS: {}", "SELEZIONATI: {}", "ZAZNACZONE: {}", "ОТМЕЧЕНО: {}", "選択中: {}", "선택됨: {}", "已勾选：{}"}},
    {"More: {}", {nullptr, "Autres : {}", "Weitere: {}", "Más: {}", "Altri: {}", "Więcej: {}", "Ещё: {}", "他: {}", "추가: {}", "其余：{}"}},
    {"Check", {nullptr, "Cocher", "Markieren", "Marcar", "Seleziona", "Zaznacz", "Отметить", "選択", "체크", "勾选"}},
    {"Group", {nullptr, "Catégorie", "Kategorie", "Categoría", "Categoria", "Kategoria", "Категория", "カテゴリー", "분류", "分类"}},
    {"Erase", {nullptr, "Effacer", "Löschen", "Borrar", "Cancella", "Usuń znak", "Стереть", "消去", "지우기", "删除"}},
    {"Clear search", {nullptr, "Vider la recherche", "Suche leeren", "Borrar búsqueda", "Cancella ricerca", "Wyczyść wyszukiwanie", "Очистить поиск", "検索をクリア", "검색 지우기", "清除搜索"}},
    {"All", {nullptr, "Tout", "Alle", "Todo", "Tutto", "Wszystko", "Все", "すべて", "전체", "全部"}},
    // ---- The menu's own page
    {"The menu itself", {nullptr, "Le menu lui-même", "Das Menü selbst", "El propio menú", "Il menu stesso", "Samo menu", "Само меню", "メニュー本体", "메뉴 자체", "菜单本身"}},
    {"Given to the game when switched, and again after each load.", {nullptr,
        "Donné au jeu à chaque bascule, et de nouveau après chaque chargement.",
        "Wird beim Umschalten an das Spiel gegeben und nach jedem Laden erneut.",
        "Se aplica al juego al cambiarlo, y de nuevo tras cada carga.",
        "Applicato al gioco quando lo cambi, e di nuovo dopo ogni caricamento.",
        "Przekazywane grze przy przełączeniu i ponownie po każdym wczytaniu.",
        "Передаётся игре при переключении и снова после каждой загрузки.",
        "切り替えたときにゲームへ反映し、ロードのたびに再適用します。",
        "전환할 때 게임에 적용되고, 불러올 때마다 다시 적용됩니다.",
        "切换时应用到游戏，每次读档后再次应用。"}},
    {"A dot at the screen's centre while you aim.", {nullptr, "Un point au centre de l'écran pendant que vous visez.", "Ein Punkt in der Bildschirmmitte, während du zielst.", "Un punto en el centro de la pantalla mientras apuntas.", "Un punto al centro dello schermo mentre miri.", "Kropka na środku ekranu podczas celowania.", "Точка в центре экрана, пока вы целитесь.", "狙っている間、画面中央に点を表示します。", "조준하는 동안 화면 중앙에 점을 표시합니다.", "瞄准时在屏幕中央显示一个点。"}},
    {"Kept from running out while on, after each load too.", {nullptr, "Ne s'épuise pas tant que c'est activé, après chaque chargement aussi.", "Läuft nicht ab, solange aktiv, auch nach jedem Laden.", "No se agota mientras esté activado, también tras cada carga.", "Non si esaurisce finché è attivo, anche dopo ogni caricamento.", "Nie wyczerpuje się, dopóki włączone, także po każdym wczytaniu.", "Не заканчивается, пока включено, и после каждой загрузки.", "有効な間は切れません。ロードのたびにも。", "켜져 있는 동안 소진되지 않으며, 불러올 때마다도 마찬가지입니다.", "开启时不会耗尽，每次读档后也一样。"}},
    {"The game's own parameters, as a mod of its tables sets them: given back when switched off.", {nullptr,
        "Les paramètres propres du jeu, comme un mod de ses tables les règle : rendus quand on l'éteint.",
        "Die eigenen Parameter des Spiels, wie eine Mod seiner Tabellen sie setzt: beim Ausschalten zurückgegeben.",
        "Los parámetros propios del juego, como los fija un mod de sus tablas: se restauran al desactivarlo.",
        "I parametri del gioco, come li imposta una mod delle sue tabelle: ripristinati quando lo spegni.",
        "Własne parametry gry, ustawione jak przez moda jej tabel: przywracane po wyłączeniu.",
        "Собственные параметры игры, как их задаёт мод её таблиц: возвращаются при выключении.",
        "ゲーム自身のパラメーターを、テーブルを書き換えるMODと同じように設定します。オフで元に戻ります。",
        "게임 자체 매개변수를 테이블 모드처럼 설정합니다. 끄면 원래대로 돌아갑니다.",
        "按修改其数据表的模组那样设置游戏自身参数：关闭时恢复原值。"}},
    {"Report a bug", {nullptr, "Signaler un bug", "Fehler melden", "Informar de un error", "Segnala un bug", "Zgłoś błąd", "Сообщить об ошибке", "バグを報告", "버그 신고", "报告错误"}},
    {"Something broke? Two clicks and we get everything we need.", {nullptr,
        "Un souci ? Deux clics et on a tout ce qu'il nous faut.",
        "Etwas kaputt? Zwei Klicks, und wir haben alles, was wir brauchen.",
        "¿Algo ha fallado? Dos clics y tenemos todo lo que necesitamos.",
        "Qualcosa non va? Due clic e abbiamo tutto ciò che ci serve.",
        "Coś nie działa? Dwa kliknięcia i mamy wszystko, czego potrzebujemy.",
        "Что-то сломалось? Два клика — и у нас есть всё нужное.",
        "不具合ですか？2クリックで必要な情報がすべて届きます。",
        "문제가 생겼나요? 두 번만 클릭하면 필요한 정보가 모두 전달됩니다.",
        "出问题了？点两下，我们就能拿到所需的一切。"}},
    {"Optional. A sentence: what you did, what went wrong. You can also write it on GitHub.", {nullptr,
        "Facultatif. Une phrase : ce que vous faisiez, ce qui n'a pas marché. Vous pouvez aussi l'écrire sur GitHub.",
        "Optional. Ein Satz: was Sie getan haben, was schiefging. Sie können es auch auf GitHub schreiben.",
        "Opcional. Una frase: qué hacías y qué falló. También puedes escribirlo en GitHub.",
        "Facoltativo. Una frase: cosa facevi e cosa non ha funzionato. Puoi anche scriverlo su GitHub.",
        "Opcjonalnie. Jedno zdanie: co robiłeś i co nie zadziałało. Możesz też napisać to na GitHubie.",
        "Необязательно. Одно предложение: что вы делали и что пошло не так. Можно написать и на GitHub.",
        "任意。何をしていて、何がうまくいかなかったかを一文で。GitHubで書いても構いません。",
        "선택 사항. 무엇을 하다가 무엇이 잘못됐는지 한 문장으로. GitHub에서 적어도 됩니다.",
        "可选。一句话：你在做什么，出了什么问题。也可以在 GitHub 上写。"}},
    {"Included", {nullptr, "Inclus", "Enthalten", "Incluido", "Incluso", "Dołączone", "Включено", "含まれる内容", "포함 내용", "包含"}},
    {"Game and mod versions, the log", {nullptr, "Versions du jeu et du mod, le journal", "Spiel- und Mod-Versionen, das Protokoll", "Versiones del juego y del mod, el registro", "Versioni del gioco e della mod, il registro", "Wersje gry i moda, dziennik", "Версии игры и мода, журнал", "ゲームとMODのバージョン、ログ", "게임과 모드 버전, 로그", "游戏和模组版本、日志"}},
    {"Your Windows user name is removed from it.", {nullptr,
        "Votre nom d'utilisateur Windows en est retiré.",
        "Ihr Windows-Benutzername wird daraus entfernt.",
        "Tu nombre de usuario de Windows se elimina.",
        "Il tuo nome utente di Windows viene rimosso.",
        "Twoja nazwa użytkownika Windows jest z niego usuwana.",
        "Ваше имя пользователя Windows из него удаляется.",
        "Windowsのユーザー名は取り除かれます。",
        "Windows 사용자 이름은 제거됩니다.",
        "其中的 Windows 用户名会被移除。"}},
    {"Report on GitHub", {nullptr, "Signaler sur GitHub", "Auf GitHub melden", "Informar en GitHub", "Segnala su GitHub", "Zgłoś na GitHubie", "Сообщить на GitHub", "GitHubで報告", "GitHub에서 신고", "在 GitHub 上报告"}},
    {"Opens your browser over the game. Free GitHub account needed. Not signed in? Sign in, then click this again.", {nullptr,
        "Ouvre votre navigateur par-dessus le jeu. Un compte GitHub (gratuit) est nécessaire. Pas connecté ? Connectez-vous, puis recliquez ici.",
        "Öffnet Ihren Browser über dem Spiel. Ein kostenloses GitHub-Konto ist nötig. Nicht angemeldet? Melden Sie sich an und klicken Sie erneut.",
        "Abre tu navegador sobre el juego. Necesitas una cuenta de GitHub gratuita. ¿Sin sesión iniciada? Inicia sesión y vuelve a pulsar aquí.",
        "Apre il browser sopra il gioco. Serve un account GitHub gratuito. Non hai effettuato l'accesso? Accedi, poi clicca di nuovo qui.",
        "Otwiera przeglądarkę nad grą. Potrzebne jest darmowe konto GitHub. Nie jesteś zalogowany? Zaloguj się i kliknij ponownie.",
        "Открывает браузер поверх игры. Нужна бесплатная учётная запись GitHub. Не вошли? Войдите и нажмите снова.",
        "ゲームの上にブラウザを開きます。無料のGitHubアカウントが必要です。未ログインの場合は、ログインしてからもう一度押してください。",
        "게임 위에 브라우저를 엽니다. 무료 GitHub 계정이 필요합니다. 로그인하지 않았다면 로그인한 뒤 다시 누르세요.",
        "在游戏上方打开浏览器。需要免费的 GitHub 账号。未登录？请先登录，然后再点一次。"}},
    {"No browser opened: the ticket's address is copied, paste it in your browser (Ctrl+V).", {nullptr,
        "Aucun navigateur ne s'est ouvert : l'adresse du ticket est copiée, collez-la dans votre navigateur (Ctrl+V).",
        "Kein Browser geöffnet: die Adresse des Tickets ist kopiert, fügen Sie sie in Ihren Browser ein (Strg+V).",
        "No se abrió ningún navegador: la dirección del ticket está copiada, pégala en tu navegador (Ctrl+V).",
        "Nessun browser aperto: l'indirizzo del ticket è copiato, incollalo nel browser (Ctrl+V).",
        "Nie otwarto przeglądarki: adres zgłoszenia jest skopiowany, wklej go w przeglądarce (Ctrl+V).",
        "Браузер не открылся: адрес обращения скопирован, вставьте его в браузер (Ctrl+V).",
        "ブラウザが開きませんでした。チケットのアドレスをコピーしたので、ブラウザに貼り付けてください（Ctrl+V）。",
        "브라우저가 열리지 않았습니다. 티켓 주소를 복사했으니 브라우저에 붙여 넣으세요(Ctrl+V).",
        "没有打开浏览器：工单地址已复制，请粘贴到浏览器中（Ctrl+V）。"}},
    {"No browser opened the bug page: set one as Windows' default browser.", {nullptr,
        "Aucun navigateur n'a ouvert la page des bugs : choisissez un navigateur par défaut dans Windows.",
        "Kein Browser hat die Fehlerseite geöffnet: legen Sie in Windows einen Standardbrowser fest.",
        "Ningún navegador abrió la página de errores: elige un navegador predeterminado en Windows.",
        "Nessun browser ha aperto la pagina dei bug: imposta un browser predefinito in Windows.",
        "Żadna przeglądarka nie otworzyła strony błędów: ustaw domyślną przeglądarkę w Windows.",
        "Ни один браузер не открыл страницу ошибок: выберите браузер по умолчанию в Windows.",
        "バグ報告ページを開けるブラウザがありません。Windowsで既定のブラウザを設定してください。",
        "버그 페이지를 연 브라우저가 없습니다. Windows에서 기본 브라우저를 설정하세요.",
        "没有浏览器打开错误页面：请在 Windows 中设置默认浏览器。"}},
    {"Copy the report", {nullptr, "Copier le rapport", "Bericht kopieren", "Copiar el informe", "Copia il rapporto", "Skopiuj raport", "Скопировать отчёт", "レポートをコピー", "보고서 복사", "复制报告"}},
    {"For Discord, Nexus or anywhere else: paste it with Ctrl+V.", {nullptr,
        "Pour Discord, Nexus ou ailleurs : collez-le avec Ctrl+V.",
        "Für Discord, Nexus oder anderswo: mit Strg+V einfügen.",
        "Para Discord, Nexus o cualquier otro sitio: pégalo con Ctrl+V.",
        "Per Discord, Nexus o altrove: incollalo con Ctrl+V.",
        "Na Discorda, Nexusa lub gdziekolwiek: wklej Ctrl+V.",
        "Для Discord, Nexus или где угодно: вставьте через Ctrl+V.",
        "Discord、Nexusなどに：Ctrl+Vで貼り付けてください。",
        "Discord, Nexus 등 어디든: Ctrl+V로 붙여 넣으세요.",
        "用于 Discord、Nexus 或其他地方：按 Ctrl+V 粘贴。"}},
    {"Opening your browser on the ticket, written for you: check it, then click Create.", {nullptr,
        "Ouverture de votre navigateur sur le ticket, déjà rédigé : relisez-le, puis cliquez sur Create.",
        "Ihr Browser öffnet das fertige Ticket: prüfen Sie es und klicken Sie auf Create.",
        "Abriendo tu navegador con el ticket ya redactado: revísalo y pulsa Create.",
        "Apertura del browser sul ticket già scritto: controllalo e clicca Create.",
        "Otwieranie przeglądarki z gotowym zgłoszeniem: sprawdź je i kliknij Create.",
        "Открывается браузер с готовым обращением: проверьте его и нажмите Create.",
        "作成済みのチケットをブラウザで開いています。確認して Create をクリックしてください。",
        "작성된 티켓을 브라우저로 여는 중입니다. 확인한 뒤 Create를 누르세요.",
        "正在浏览器中打开写好的工单：检查后点击 Create。"}},
    {"The report is written, but another program holds the clipboard: try again in a moment.", {nullptr,
        "Le rapport est écrit, mais un autre programme occupe le presse-papiers : réessayez dans un instant.",
        "Der Bericht ist geschrieben, aber ein anderes Programm belegt die Zwischenablage: versuchen Sie es gleich noch einmal.",
        "El informe está escrito, pero otro programa ocupa el portapapeles: inténtalo de nuevo en un momento.",
        "Il rapporto è scritto, ma un altro programma occupa gli appunti: riprova tra poco.",
        "Raport jest zapisany, ale inny program zajmuje schowek: spróbuj ponownie za chwilę.",
        "Отчёт записан, но буфер обмена занят другой программой: попробуйте ещё раз через мгновение.",
        "レポートは書き出しましたが、別のプログラムがクリップボードを使用中です。少し待ってからもう一度試してください。",
        "보고서는 작성됐지만 다른 프로그램이 클립보드를 사용 중입니다. 잠시 후 다시 시도하세요.",
        "报告已写入，但剪贴板被其他程序占用：请稍后再试。"}},
    {"Report copied. Paste it (Ctrl+V) in Discord, Nexus or a message.", {nullptr,
        "Rapport copié. Collez-le (Ctrl+V) dans Discord, Nexus ou un message.",
        "Bericht kopiert. Fügen Sie ihn (Strg+V) in Discord, Nexus oder eine Nachricht ein.",
        "Informe copiado. Pégalo (Ctrl+V) en Discord, Nexus o un mensaje.",
        "Rapporto copiato. Incollalo (Ctrl+V) su Discord, Nexus o in un messaggio.",
        "Raport skopiowany. Wklej go (Ctrl+V) na Discordzie, Nexusie lub w wiadomości.",
        "Отчёт скопирован. Вставьте его (Ctrl+V) в Discord, Nexus или сообщение.",
        "レポートをコピーしました。Discord、Nexus、メッセージに貼り付けてください（Ctrl+V）。",
        "보고서를 복사했습니다. Discord, Nexus 또는 메시지에 붙여 넣으세요(Ctrl+V).",
        "报告已复制。粘贴（Ctrl+V）到 Discord、Nexus 或消息中。"}},
    {"Couldn't write the report. Try again, or restart the game.", {nullptr,
        "Impossible d'écrire le rapport. Réessayez, ou relancez le jeu.",
        "Der Bericht konnte nicht geschrieben werden. Versuchen Sie es erneut oder starten Sie das Spiel neu.",
        "No se pudo escribir el informe. Inténtalo de nuevo o reinicia el juego.",
        "Impossibile scrivere il rapporto. Riprova o riavvia il gioco.",
        "Nie udało się zapisać raportu. Spróbuj ponownie lub uruchom grę ponownie.",
        "Не удалось записать отчёт. Попробуйте снова или перезапустите игру.",
        "レポートを書き出せませんでした。もう一度試すか、ゲームを再起動してください。",
        "보고서를 작성하지 못했습니다. 다시 시도하거나 게임을 다시 시작하세요.",
        "无法写入报告。请重试，或重新启动游戏。"}},
    {"What happened", {nullptr, "Ce qui s'est passé", "Was passiert ist", "Qué ha pasado", "Cosa è successo", "Co się stało", "Что произошло", "何が起きたか", "무슨 일이 있었나요", "发生了什么"}},
    {"Game", {nullptr, "Jeu", "Spiel", "Juego", "Gioco", "Gra", "Игра", "ゲーム", "게임", "游戏"}},
    {"Language", {nullptr, "Langue", "Sprache", "Idioma", "Lingua", "Język", "Язык", "言語", "언어", "语言"}},
    {"Automatic", {nullptr, "Automatique", "Automatisch", "Automático", "Automatica", "Automatyczny", "Автоматически", "自動", "자동", "自动"}},
    {"The menu's language. Automatic follows Windows.", {nullptr, "La langue du menu. Automatique suit Windows.", "Die Sprache des Menüs. Automatisch folgt Windows.", "El idioma del menú. Automático sigue a Windows.", "La lingua del menu. Automatica segue Windows.", "Język menu. Automatyczny podąża za Windows.", "Язык меню. «Автоматически» следует языку Windows.", "メニューの言語。自動はWindowsに従います。", "메뉴 언어입니다. 자동은 Windows를 따릅니다.", "菜单语言。“自动”跟随 Windows。"}},
    {"Dawn light", {nullptr, "Lumière d'aube", "Morgenlicht", "Luz del alba", "Luce dell'alba", "Światło świtu", "Свет зари", "夜明けの光", "새벽빛", "破晓之光"}},
    // ---- Player module
    {"Player", {nullptr, "Joueur", "Spieler", "Jugador", "Giocatore", "Gracz", "Игрок", "プレイヤー", "플레이어", "玩家"}},
    {"{}: what the character controlled keeps", {nullptr, "{} : ce que garde le personnage contrôlé", "{}: was die gesteuerte Figur behält", "{}: lo que conserva el personaje controlado", "{}: ciò che mantiene il personaggio controllato", "{}: co zachowuje sterowana postać", "{}: что сохраняет управляемый персонаж", "{}: 操作中のキャラクターが保持するもの", "{}: 조종 중인 캐릭터가 유지하는 것", "{}：所控角色保持的状态"}},
    {"Infinite Health", {nullptr, "Santé infinie", "Unendliche Gesundheit", "Salud infinita", "Salute infinita", "Nieskończone zdrowie", "Бесконечное здоровье", "体力無限", "무한 체력", "无限生命"}},
    {"At 1, the game's own; the game keeps the number set.", {nullptr,
        "À 1, la valeur du jeu ; le jeu garde le nombre réglé.",
        "Bei 1 der Wert des Spiels; das Spiel behält die eingestellte Zahl.",
        "En 1, el valor del juego; el juego mantiene el número fijado.",
        "A 1, il valore del gioco; il gioco mantiene il numero impostato.",
        "Przy 1 wartość gry; gra utrzymuje ustawioną liczbę.",
        "При 1 — значение игры; игра держит заданное число.",
        "1でゲーム本来の値。設定した数値をゲームが保つ。",
        "1이면 게임 기본값이며, 게임이 설정한 수치를 유지합니다.",
        "为1时是游戏原值；游戏保持所设数值。"}},
    {"At ×1, the game's own; the game keeps the factor chosen.", {nullptr,
        "À ×1, la valeur du jeu ; le jeu garde le facteur choisi.",
        "Bei ×1 der Wert des Spiels; das Spiel behält den gewählten Faktor.",
        "En ×1, el valor del juego; el juego mantiene el factor elegido.",
        "A ×1, il valore del gioco; il gioco mantiene il fattore scelto.",
        "Przy ×1 wartość gry; gra utrzymuje wybrany mnożnik.",
        "При ×1 — значение игры; игра держит выбранный множитель.",
        "×1でゲーム本来の値。選んだ倍率をゲームが保つ。",
        "×1이면 게임 기본값이며, 게임이 선택한 배율을 유지합니다.",
        "为×1时是游戏原值；游戏保持所选倍率。"}},
    {"Off", {nullptr, "Non", "Aus", "No", "No", "Wył.", "Выкл.", "オフ", "끔", "关"}},
    {"{}% a second", {nullptr, "{} % par seconde", "{} % pro Sekunde", "{} % por segundo", "{}% al secondo", "{}% na sekundę", "{}% в секунду", "毎秒{}%", "초당 {}%", "每秒{}%"}},
    {"Keeps {} at its maximum.", {nullptr, "Garde « {} » au maximum.", "Hält „{}“ auf dem Maximum.", "Mantiene «{}» al máximo.", "Mantiene «{}» al massimo.", "Utrzymuje „{}” na maksimum.", "Держит «{}» на максимуме.", "「{}」を最大に保ちます。", "'{}'을(를) 최대로 유지합니다.", "使“{}”保持最大值。"}},
    {"Removes {} as soon as it comes back.", {nullptr, "Retire « {} » dès que l'effet revient.", "Entfernt „{}“, sobald es zurückkehrt.", "Quita «{}» en cuanto vuelve.", "Rimuove «{}» appena ritorna.", "Usuwa „{}”, gdy tylko wróci.", "Снимает «{}», как только эффект возвращается.", "「{}」が戻るたびに解除します。", "'{}'이(가) 돌아오면 바로 제거합니다.", "“{}”一出现就将其移除。"}},
    {"The game keeps this while it is on.", {nullptr, "Le jeu garde ceci tant que c'est activé.", "Das Spiel behält dies, solange es aktiv ist.", "El juego lo mantiene mientras esté activado.", "Il gioco lo mantiene finché è attivo.", "Gra utrzymuje to, dopóki jest włączone.", "Игра сохраняет это, пока опция включена.", "オンの間、ゲームがこれを維持します。", "켜져 있는 동안 게임이 이를 유지합니다.", "开启期间游戏会保持此状态。"}},
    {"Super damage", {nullptr, "Super dégâts", "Superschaden", "Superdaño", "Super danno", "Superobrażenia", "Суперурон", "スーパーダメージ", "슈퍼 데미지", "超级伤害"}},
    {"Other characters die from the first hit.", {nullptr, "Les autres personnages meurent au premier coup.", "Andere Figuren sterben beim ersten Treffer.", "Los demás personajes mueren con el primer golpe.", "Gli altri personaggi muoiono al primo colpo.", "Inne postacie giną od pierwszego ciosu.", "Другие персонажи умирают с первого удара.", "他のキャラクターは一撃で倒れます。", "다른 캐릭터는 첫 타격에 쓰러집니다.", "其他角色一击即死。"}},
    {"Base damage", {nullptr, "Dégâts de base", "Grundschaden", "Daño base", "Danno base", "Obrażenia bazowe", "Базовый урон", "基本ダメージ", "기본 피해", "基础伤害"}},
    {"Weight", {nullptr, "Poids", "Gewicht", "Peso", "Peso", "Waga", "Вес", "重量", "무게", "重量"}},
    {"Health", {nullptr, "Santé", "Gesundheit", "Salud", "Salute", "Zdrowie", "Здоровье", "体力", "체력", "生命"}},
    {"Through the game's own function: its interface and saves follow.", {nullptr, "Par la fonction du jeu lui-même : son interface et ses sauvegardes suivent.", "Über die spieleigene Funktion: Oberfläche und Spielstände ziehen mit.", "Con la propia función del juego: su interfaz y sus partidas guardadas lo reflejan.", "Tramite la funzione del gioco stesso: interfaccia e salvataggi si aggiornano.", "Przez funkcję samej gry: jej interfejs i zapisy to uwzględniają.", "Через функцию самой игры: её интерфейс и сохранения это учитывают.", "ゲーム自身の機能を使うため、画面とセーブに反映されます。", "게임 자체 기능을 사용하므로 화면과 저장에 반영됩니다.", "通过游戏自身的功能完成：界面和存档都会同步。"}},
    {"Inventory", {nullptr, "Inventaire", "Inventar", "Inventario", "Inventario", "Ekwipunek", "Инвентарь", "インベントリ", "인벤토리", "物品栏"}},
    {"Add items", {nullptr, "Ajouter des objets", "Gegenstände hinzufügen", "Añadir objetos", "Aggiungi oggetti", "Dodaj przedmioty", "Добавить предметы", "アイテム追加", "아이템 추가", "添加物品"}},
    {"Add", {nullptr, "Ajouter", "Hinzufügen", "Añadir", "Aggiungi", "Dodaj", "Добавить", "追加", "추가", "添加"}},
    {"Remove", {nullptr, "Retirer", "Entfernen", "Quitar", "Rimuovi", "Usuń", "Убрать", "削除", "제거", "移除"}},
    {"Items carried: {}", {nullptr, "Objets portés : {}", "Getragene Gegenstände: {}", "Objetos llevados: {}", "Oggetti trasportati: {}", "Noszone przedmioty: {}", "Предметов при себе: {}", "所持アイテム: {}", "소지 아이템: {}", "携带物品：{}"}},
    {"Items in the catalog: {}", {nullptr, "Objets du catalogue : {}", "Gegenstände im Katalog: {}", "Objetos en el catálogo: {}", "Oggetti nel catalogo: {}", "Przedmioty w katalogu: {}", "Предметов в каталоге: {}", "カタログのアイテム: {}", "카탈로그 아이템: {}", "图鉴物品：{}"}},
    {"Reading the catalog", {nullptr, "Lecture du catalogue", "Katalog wird gelesen", "Leyendo el catálogo", "Lettura del catalogo", "Odczyt katalogu", "Чтение каталога", "カタログを読み込み中", "카탈로그 읽는 중", "正在读取目录"}},
    {"Load a save first", {nullptr, "Chargez d'abord une sauvegarde", "Zuerst einen Spielstand laden", "Carga primero una partida", "Carica prima un salvataggio", "Najpierw wczytaj zapis", "Сначала загрузите сохранение", "先にセーブデータをロードしてください", "먼저 저장 파일을 불러오세요", "请先读取存档"}},
    {"{}: the game refused it", {nullptr, "{} : le jeu l'a refusé", "{}: vom Spiel abgelehnt", "{}: el juego lo rechazó", "{}: il gioco l'ha rifiutato", "{}: gra odmówiła", "{}: игра отказала", "{}：ゲームが拒否しました", "{}: 게임이 거부했습니다", "{}：游戏拒绝了"}},
    {"Reading the levels", {nullptr, "Lecture des niveaux", "Stufen werden gelesen", "Leyendo los niveles", "Lettura dei livelli", "Odczyt poziomów", "Чтение уровней", "レベルを読み込み中", "레벨 읽는 중", "正在读取等级"}},
    {"Right raises it; the game never lowers a level.", {nullptr, "Droite l'augmente ; le jeu ne baisse jamais un niveau.", "Rechts erhöht sie; das Spiel senkt nie eine Stufe.", "Derecha lo sube; el juego nunca baja un nivel.", "Destra lo aumenta; il gioco non abbassa mai un livello.", "W prawo podnosi; gra nigdy nie obniża poziomu.", "Вправо — повысить; игра никогда не понижает уровень.", "右で上がる。ゲームはレベルを下げない。", "오른쪽으로 올립니다. 게임은 레벨을 내리지 않습니다.", "向右提升；游戏从不降低等级。"}},
    {"Reading the items carried", {nullptr, "Lecture des objets portés", "Getragene Gegenstände werden gelesen", "Leyendo los objetos llevados", "Lettura degli oggetti trasportati", "Odczyt noszonych przedmiotów", "Чтение предметов при себе", "所持アイテムを読み込み中", "소지 아이템 읽는 중", "正在读取携带物品"}},
    {"Click it again to teleport there", {nullptr, "Cliquez à nouveau pour vous y téléporter", "Erneut klicken, um sich dorthin zu teleportieren", "Haz clic otra vez para teletransportarte allí", "Clicca di nuovo per teletrasportarti lì", "Kliknij ponownie, aby się tam teleportować", "Нажмите ещё раз, чтобы телепортироваться туда", "もう一度クリックするとそこへテレポートします", "다시 클릭하면 그곳으로 순간이동합니다", "再次点击即可传送到那里"}},
    {"No teleport into or out of a dungeon or a cave: only between places of the open map", {nullptr, "Pas de téléportation vers ou depuis un donjon ou une grotte : seulement entre lieux de la carte à ciel ouvert", "Keine Teleportation in oder aus einem Dungeon oder einer Höhle: nur zwischen Orten der offenen Karte", "No hay teletransporte hacia o desde una mazmorra o una cueva: solo entre lugares del mapa abierto", "Niente teletrasporto verso o da un dungeon o una grotta: solo tra luoghi della mappa aperta", "Brak teleportacji do lub z lochu albo jaskini: tylko między miejscami otwartej mapy", "Нельзя телепортироваться в подземелье или пещеру и из них: только между местами открытой карты", "ダンジョンや洞窟への、またはそこからのテレポートはできません：開けたマップの場所の間だけです", "던전이나 동굴로, 또는 그곳에서 순간이동할 수 없습니다: 열린 지도의 장소 사이에서만 가능합니다", "无法传送进出地下城或洞穴：只能在开放地图的地点之间传送"}},
    {"No teleport to another world: only within the one the character is in", {nullptr, "Pas de téléport vers un autre monde : seulement dans celui où se trouve le personnage", "Keine Teleportation in eine andere Welt: nur innerhalb der, in der sich die Figur befindet", "No hay teletransporte a otro mundo: solo dentro de aquel en el que está el personaje", "Nessun teletrasporto verso un altro mondo: solo all'interno di quello in cui si trova il personaggio", "Brak teleportacji do innego świata: tylko w obrębie tego, w którym jest postać", "Нельзя телепортироваться в другой мир: только в пределах того, где находится персонаж", "別の世界へはテレポートできません: キャラクターがいる世界の中だけです", "다른 세계로는 순간이동할 수 없습니다: 캐릭터가 있는 세계 안에서만 가능합니다", "无法传送到另一个世界：只能在角色所在的世界内传送"}},
    {"Fast travel point", {nullptr, "Point de voyage rapide", "Schnellreisepunkt", "Punto de viaje rápido", "Punto di viaggio rapido", "Punkt szybkiej podróży", "Точка быстрого перемещения", "ファストトラベル地点", "빠른 이동 지점", "快速旅行点"}},
    {"Loading the map", {nullptr, "Chargement de la carte", "Karte wird geladen", "Cargando el mapa", "Caricamento della mappa", "Wczytywanie mapy", "Загрузка карты", "マップを読み込み中", "지도 불러오는 중", "正在加载地图"}},
    {"Loading pictures {}/{}", {nullptr, "Chargement des images {}/{}", "Bilder werden geladen {}/{}", "Cargando imágenes {}/{}", "Caricamento immagini {}/{}", "Wczytywanie obrazów {}/{}", "Загрузка изображений {}/{}", "画像を読み込み中 {}/{}", "이미지 불러오는 중 {}/{}", "正在加载图片 {}/{}"}},
    {"Waiting for a game to be loaded", {nullptr, "En attente du chargement d'une partie", "Warten auf ein geladenes Spiel", "Esperando a que se cargue una partida", "In attesa del caricamento di una partita", "Oczekiwanie na wczytanie gry", "Ожидание загрузки игры", "ゲームの読み込みを待っています", "게임을 불러오기를 기다리는 중", "等待载入游戏"}},
    {"Reading the catalog: {}/{}", {nullptr, "Lecture du catalogue : {}/{}", "Katalog wird gelesen: {}/{}", "Leyendo el catálogo: {}/{}", "Lettura del catalogo: {}/{}", "Odczyt katalogu: {}/{}", "Чтение каталога: {}/{}", "カタログを読み込み中: {}/{}", "카탈로그 읽는 중: {}/{}", "正在读取图鉴：{}/{}"}},
    {"Reading the catalog: {}", {nullptr, "Lecture du catalogue : {}", "Katalog wird gelesen: {}", "Leyendo el catálogo: {}", "Lettura del catalogo: {}", "Odczyt katalogu: {}", "Чтение каталога: {}", "カタログを読み込み中: {}", "카탈로그 읽는 중: {}", "正在读取图鉴：{}"}},
    {"Catalog not readable in this game version", {nullptr, "Catalogue illisible dans cette version du jeu", "Katalog in dieser Spielversion nicht lesbar", "Catálogo ilegible en esta versión del juego", "Catalogo non leggibile in questa versione del gioco", "Katalog nieczytelny w tej wersji gry", "Каталог не читается в этой версии игры", "このバージョンのゲームではカタログを読めません", "이 게임 버전에서는 카탈로그를 읽을 수 없습니다", "此游戏版本无法读取图鉴"}},
    {"Game functions cannot be called", {nullptr, "Les fonctions du jeu ne peuvent pas être appelées", "Spielfunktionen können nicht aufgerufen werden", "No se pueden llamar las funciones del juego", "Impossibile chiamare le funzioni del gioco", "Nie można wywołać funkcji gry", "Функции игры недоступны", "ゲームの機能を呼び出せません", "게임 기능을 호출할 수 없습니다", "无法调用游戏功能"}},
    {"Not an Unreal game", {nullptr, "Ce n'est pas un jeu Unreal", "Kein Unreal-Spiel", "No es un juego de Unreal", "Non è un gioco Unreal", "To nie jest gra na Unreal", "Это не игра на Unreal", "Unrealのゲームではありません", "Unreal 게임이 아닙니다", "不是虚幻引擎游戏"}},
    {"{} is unique: it is owned already", {nullptr, "{} est unique : déjà possédé", "{} ist einzigartig: bereits im Besitz", "{} es único: ya lo tienes", "{} è unico: già posseduto", "{} jest unikatowy: już posiadany", "{} уникален: уже есть", "{}は唯一のもので、すでに所持しています", "{}은(는) 고유 아이템이며 이미 보유 중입니다", "{}是唯一物品：已拥有"}},
    {"OWNED", {nullptr, "POSSÉDÉ", "IM BESITZ", "EN POSESIÓN", "POSSEDUTO", "POSIADANE", "ЕСТЬ", "所持済み", "보유 중", "已拥有"}},
    {"KEPT", {nullptr, "GARDÉ", "GESCHÜTZT", "PROTEGIDO", "PROTETTO", "CHRONIONE", "ЗАЩИЩЕНО", "保護", "보호됨", "受保护"}},
    {"Other items", {nullptr, "Autres objets", "Sonstige Gegenstände", "Otros objetos", "Altri oggetti", "Inne przedmioty", "Прочие предметы", "その他のアイテム", "기타 아이템", "其他物品"}},
    {"{} is not in the catalog: it cannot be added", {nullptr, "{} n'est pas dans le catalogue : impossible de l'ajouter", "{} ist nicht im Katalog und kann nicht hinzugefügt werden", "{} no está en el catálogo: no se puede añadir", "{} non è nel catalogo: impossibile aggiungerlo", "{} nie ma w katalogu: nie można dodać", "{} нет в каталоге: добавить нельзя", "{}はカタログにないため追加できません", "{}은(는) 카탈로그에 없어 추가할 수 없습니다", "{} 不在图鉴中，无法添加"}},
    {"Could not add {}", {nullptr, "Impossible d'ajouter {}", "{} konnte nicht hinzugefügt werden", "No se pudo añadir {}", "Impossibile aggiungere {}", "Nie udało się dodać: {}", "Не удалось добавить: {}", "{}を追加できませんでした", "{}을(를) 추가하지 못했습니다", "无法添加 {}"}},
    {"Added {}", {nullptr, "Ajouté : {}", "Hinzugefügt: {}", "Añadido: {}", "Aggiunto: {}", "Dodano: {}", "Добавлено: {}", "追加しました: {}", "추가함: {}", "已添加：{}"}},
    {"Removed {} gold", {nullptr, "{} pièces d'or retirées", "{} Gold entfernt", "{} de oro quitado", "{} oro rimosso", "Usunięto {} złota", "Убрано золота: {}", "ゴールドを{}減らしました", "골드 {} 제거함", "已移除 {} 金币"}},
    {"Removed {}", {nullptr, "Retiré : {}", "Entfernt: {}", "Quitado: {}", "Rimosso: {}", "Usunięto: {}", "Убрано: {}", "削除しました: {}", "제거함: {}", "已移除：{}"}},
    {"Could not remove {}", {nullptr, "Impossible de retirer {}", "{} konnte nicht entfernt werden", "No se pudo quitar {}", "Impossibile rimuovere {}", "Nie udało się usunąć: {}", "Не удалось убрать: {}", "{}を削除できませんでした", "{}을(를) 제거하지 못했습니다", "无法移除 {}"}},
    {"Added {} gold", {nullptr, "{} pièces d'or ajoutées", "{} Gold hinzugefügt", "Añadidos {} de oro", "Aggiunte {} monete d'oro", "Dodano złoto: {}", "Добавлено золота: {}", "ゴールドを{}追加しました", "골드 {} 추가됨", "已增加 {} 金币"}},
    {"Could not add gold", {nullptr, "Impossible d'ajouter l'or", "Gold konnte nicht hinzugefügt werden", "No se pudo añadir el oro", "Impossibile aggiungere l'oro", "Nie udało się dodać złota", "Не удалось добавить золото", "ゴールドを追加できませんでした", "골드를 추가하지 못했습니다", "无法增加金币"}},
    {"Not available in this game version", {nullptr, "Indisponible dans cette version du jeu", "In dieser Spielversion nicht verfügbar", "No disponible en esta versión del juego", "Non disponibile in questa versione del gioco", "Niedostępne w tej wersji gry", "Недоступно в этой версии игры", "このバージョンのゲームでは使用できません", "이 게임 버전에서는 사용할 수 없음", "此游戏版本不可用"}},
    {"Not available", {nullptr, "Indisponible", "Nicht verfügbar", "No disponible", "Non disponibile", "Niedostępne", "Недоступно", "使用できません", "사용할 수 없음", "不可用"}},
    {"Shortcut", {nullptr, "Raccourci", "Tastenkürzel", "Atajo", "Scorciatoia", "Skrót", "Горячая клавиша", "ショートカット", "단축키", "快捷键"}},
    {"Shortcuts", {nullptr, "Raccourcis", "Tastenkürzel", "Atajos", "Scorciatoie", "Skróty", "Горячие клавиши", "ショートカット", "단축키", "快捷键"}},
    {"No shortcut yet: K on a switch or an action gives one", {nullptr, "Aucun raccourci pour l'instant : K sur un interrupteur ou une action en donne un", "Noch kein Tastenkürzel: K auf einem Schalter oder einer Aktion vergibt eines", "Aún no hay atajos: K sobre un interruptor o una acción asigna uno", "Nessuna scorciatoia per ora: K su un interruttore o un'azione ne assegna una", "Brak skrótów: K na przełączniku lub akcji przypisuje skrót", "Горячих клавиш пока нет: K на переключателе или действии назначает клавишу", "ショートカットはまだありません：スイッチやアクションで K を押すと設定できます", "아직 단축키가 없습니다: 스위치나 동작에서 K를 누르면 지정됩니다", "尚无快捷键：在开关或操作上按 K 即可设置"}},
    {"Shortcuts given: {}", {nullptr, "Raccourcis affectés : {}", "Vergebene Tastenkürzel: {}", "Atajos asignados: {}", "Scorciatoie assegnate: {}", "Przypisane skróty: {}", "Назначено клавиш: {}", "設定済みのショートカット：{}", "지정된 단축키: {}", "已设置的快捷键：{}"}},
    {"Remove every shortcut", {nullptr, "Retirer tous les raccourcis", "Alle Tastenkürzel entfernen", "Quitar todos los atajos", "Rimuovi tutte le scorciatoie", "Usuń wszystkie skróty", "Убрать все горячие клавиши", "すべてのショートカットを削除", "모든 단축키 제거", "移除所有快捷键"}},
    {"Press Enter again to remove every shortcut", {nullptr, "Appuie de nouveau sur Entrée pour retirer tous les raccourcis", "Erneut Enter drücken, um alle Tastenkürzel zu entfernen", "Pulsa Intro de nuevo para quitar todos los atajos", "Premi di nuovo Invio per rimuovere tutte le scorciatoie", "Naciśnij ponownie Enter, aby usunąć wszystkie skróty", "Нажмите Enter ещё раз, чтобы убрать все горячие клавиши", "もう一度 Enter を押すと、すべてのショートカットを削除します", "모든 단축키를 제거하려면 Enter를 한 번 더 누르세요", "再次按 Enter 以移除所有快捷键"}},
    {"Shortcuts removed: {}", {nullptr, "Raccourcis retirés : {}", "Entfernte Tastenkürzel: {}", "Atajos quitados: {}", "Scorciatoie rimosse: {}", "Usunięte skróty: {}", "Убрано горячих клавиш: {}", "削除したショートカット：{}", "제거된 단축키: {}", "已移除的快捷键：{}"}},
    {"Asks a second press, within 4 seconds.", {nullptr, "Demande un second appui, dans les 4 secondes.", "Verlangt einen zweiten Druck innerhalb von 4 Sekunden.", "Pide una segunda pulsación, en menos de 4 segundos.", "Richiede una seconda pressione, entro 4 secondi.", "Wymaga drugiego naciśnięcia w ciągu 4 sekund.", "Требует повторного нажатия в течение 4 секунд.", "4 秒以内にもう一度押す必要があります。", "4초 안에 한 번 더 눌러야 합니다.", "需在 4 秒内再按一次。"}},
    {"Press a key...", {nullptr, "Appuie sur une touche…", "Taste drücken…", "Pulsa una tecla…", "Premi un tasto…", "Naciśnij klawisz…", "Нажмите клавишу…", "キーを押してください…", "키를 누르세요…", "请按一个键…"}},
    {"+ Shortcut", {nullptr, "+ Raccourci", "+ Tastenkürzel", "+ Atajo", "+ Scorciatoia", "+ Skrót", "+ Клавиша", "+ ショートカット", "+ 단축키", "+ 快捷键"}},
    {"{} moved from {}", {nullptr, "{} retiré de {}", "{} von {} entfernt", "{} quitado de {}", "{} tolta da {}", "{} usunięty z {}", "{} снята с «{}»", "{} を {} から外しました", "{}을(를) {}에서 해제했습니다", "已将 {} 从 {} 移除"}},
    {"K, or a click on + Shortcut: a key for it, menu closed", {nullptr, "K, ou un clic sur + Raccourci : une touche pour l'utiliser menu fermé", "K oder ein Klick auf + Tastenkürzel: eine Taste dafür, bei geschlossenem Menü", "K, o un clic en + Atajo: una tecla para usarlo con el menú cerrado", "K, o un clic su + Scorciatoia: un tasto per usarlo a menu chiuso", "K lub kliknięcie + Skrót: klawisz do użycia przy zamkniętym menu", "K или щелчок по «+ Клавиша»: клавиша для вызова при закрытом меню", "K か「+ ショートカット」をクリック：メニューを閉じたまま使うキー", "K 또는 + 단축키 클릭: 메뉴를 닫은 채 쓰는 키", "按 K 或点击 + 快捷键：设置一个在菜单关闭时使用的键"}},
    {"Support {}", {nullptr, "Support {}", "Unterstützung {}", "Soporte {}", "Supporto {}", "Wsparcie {}", "Поддержка {}", "対応 {}", "지원 {}", "支持 {}"}},
    {"Game {}", {nullptr, "Jeu {}", "Spiel {}", "Juego {}", "Gioco {}", "Gra {}", "Игра {}", "ゲーム {}", "게임 {}", "游戏 {}"}},
    {"Items used are not consumed.", {nullptr, "Les objets utilisés ne sont pas consommés.", "Benutzte Gegenstände werden nicht verbraucht.",
                                       "Los objetos usados no se consumen.", "Gli oggetti usati non vengono consumati.",
                                       "Użyte przedmioty nie są zużywane.", "Использованные предметы не расходуются.",
                                       "使ったアイテムは消費されない。", "사용한 아이템이 소모되지 않습니다.", "使用的物品不会被消耗。"}},
    {"Time of day", {nullptr, "Moment de la journée", "Tageszeit", "Momento del día", "Momento della giornata", "Pora dnia", "Время суток", "時間帯", "시간대", "时段"}},
    {"Weather", {nullptr, "Météo", "Wetter", "Clima", "Meteo", "Pogoda", "Погода", "天候", "날씨", "天气"}},
    {"Season", {nullptr, "Saison", "Jahreszeit", "Estación", "Stagione", "Pora roku", "Время года", "季節", "계절", "季节"}},
    {"The clock goes to the time chosen, once the choice stays on it a moment or the menu closes.", {nullptr, "L'horloge passe à l'heure choisie, dès que le choix reste un instant dessus ou que le menu se ferme.", "Die Uhr springt auf die gewählte Zeit, sobald die Auswahl einen Moment darauf bleibt oder das Menü schließt.", "El reloj pasa a la hora elegida en cuanto la selección se queda un momento en ella o se cierra el menú.", "L'orologio passa all'ora scelta non appena la scelta resta un attimo su di essa o il menu si chiude.", "Zegar przechodzi na wybraną porę, gdy wybór zatrzyma się na niej na chwilę lub menu się zamknie.", "Часы переходят на выбранное время, как только выбор задержится на нём или меню закроется.", "選んだ時間帯に、選択が少し留まるかメニューを閉じると時計が進みます。", "선택이 잠시 머무르거나 메뉴를 닫으면 시계가 선택한 시간으로 바뀝니다.", "选择停留片刻或关闭菜单后，时钟即跳到所选时段。"}},
    {"The weather changes to the one chosen and stays after each load, until Natural weather.", {nullptr, "La météo passe à celle choisie et le reste après chaque chargement, jusqu'à Météo naturelle.", "Das Wetter wechselt zum gewählten und bleibt nach jedem Laden, bis Natürliches Wetter.", "El clima cambia al elegido y se mantiene tras cada carga, hasta Clima natural.", "Il meteo passa a quello scelto e resta dopo ogni caricamento, fino a Meteo naturale.", "Pogoda zmienia się na wybraną i pozostaje po każdym wczytaniu, aż do Naturalna pogoda.", "Погода меняется на выбранную и сохраняется после каждой загрузки, пока не выбрана Естественная погода.", "選んだ天候に変わり、「自然な天候」を選ぶまでロード後も続きます。", "선택한 날씨로 바뀌고, 자연 날씨를 고를 때까지 불러온 뒤에도 유지됩니다.", "天气变为所选天气，每次加载后仍保持，直到选择自然天气。"}},
    {"Natural weather", {nullptr, "Météo naturelle", "Natürliches Wetter", "Clima natural", "Meteo naturale", "Naturalna pogoda", "Естественная погода", "自然な天候", "자연 날씨", "自然天气"}},
    {"The season changes to the one chosen, once the choice stays on it a moment or the menu closes.", {nullptr, "La saison passe à celle choisie, dès que le choix reste un instant dessus ou que le menu se ferme.", "Die Jahreszeit wechselt zur gewählten, sobald die Auswahl einen Moment darauf bleibt oder das Menü schließt.", "La estación cambia a la elegida en cuanto la selección se queda un momento en ella o se cierra el menú.", "La stagione passa a quella scelta non appena la scelta resta un attimo su di essa o il menu si chiude.", "Pora roku zmienia się na wybraną, gdy wybór zatrzyma się na niej na chwilę lub menu się zamknie.", "Время года меняется на выбранное, как только выбор задержится на нём или меню закроется.", "選択が少し留まるかメニューを閉じると、選んだ季節に変わります。", "선택이 잠시 머무르거나 메뉴를 닫으면 선택한 계절로 바뀝니다.", "选择停留片刻或关闭菜单后，季节即变为所选季节。"}},
    {"Fly", {nullptr, "Voler", "Fliegen", "Volar", "Volare", "Latanie", "Полёт", "飛行", "비행", "飞行"}},
    {"The character flies with the game's own keys: moving along the view, jump (or E) up, crouch (or Q) down, sprint faster.",
     {nullptr, "Le personnage vole avec les touches du jeu : déplacement dans la direction du regard, saut (ou E) pour monter, accroupi (ou A) pour descendre, sprint pour aller plus vite.",
      "Die Figur fliegt mit den Tasten des Spiels: Bewegung in Blickrichtung, Springen (oder E) hoch, Ducken (oder Q) runter, Sprinten schneller.",
      "El personaje vuela con las teclas del juego: movimiento según la mirada, saltar (o E) sube, agacharse (o Q) baja, esprintar más rápido.",
      "Il personaggio vola con i tasti del gioco: movimento nella direzione dello sguardo, salto (o E) su, accovacciarsi (o Q) giù, scatto più veloce.",
      "Postać lata z klawiszami gry: ruch w kierunku spojrzenia, skok (lub E) w górę, kucanie (lub Q) w dół, sprint szybciej.",
      "Персонаж летает на клавишах игры: движение по направлению взгляда, прыжок (или E) вверх, присед (или Q) вниз, бег быстрее.",
      "キャラクターがゲームのキーで飛ぶ：視線の方向へ移動、ジャンプ（またはE）で上昇、しゃがみ（またはQ）で下降、ダッシュで加速。",
      "캐릭터가 게임 키로 납니다: 시선 방향으로 이동, 점프(또는 E) 상승, 웅크리기(또는 Q) 하강, 질주 가속.",
      "角色用游戏按键飞行：沿视线方向移动，跳跃（或E）上升，蹲下（或Q）下降，冲刺加速。"}},
    {"Fly turned off: the free camera is on", {nullptr, "Vol désactivé : la caméra libre est active", "Fliegen aus: die freie Kamera ist an",
                                               "Vuelo desactivado: la cámara libre está activa", "Volo disattivato: la telecamera libera è attiva",
                                               "Latanie wyłączone: wolna kamera jest włączona", "Полёт выключен: включена свободная камера",
                                               "飛行をオフにしました：フリーカメラがオンです", "비행 꺼짐: 자유 카메라가 켜져 있습니다", "飞行已关闭：自由视角已开启"}},
    {"Free camera turned off: flying is on", {nullptr, "Caméra libre désactivée : le vol est actif", "Freie Kamera aus: Fliegen ist an",
                                              "Cámara libre desactivada: el vuelo está activo", "Telecamera libera disattivata: il volo è attivo",
                                              "Wolna kamera wyłączona: latanie jest włączone", "Свободная камера выключена: включён полёт",
                                              "フリーカメラをオフにしました：飛行がオンです", "자유 카메라 꺼짐: 비행이 켜져 있습니다", "自由视角已关闭：飞行已开启"}},
    {"Free crafting", {nullptr, "Fabrication gratuite", "Kostenloses Herstellen", "Fabricación gratuita", "Creazione gratuita", "Darmowe wytwarzanie", "Бесплатное создание", "無料クラフト", "무료 제작", "免费制作"}},
    {"Kill nearby enemies", {nullptr, "Tuer les ennemis proches", "Gegner in der Nähe töten", "Matar a los enemigos cercanos", "Uccidi i nemici vicini", "Zabij pobliskich wrogów", "Убить ближайших врагов", "近くの敵を倒す", "근처 적 처치", "杀死附近的敌人"}},
    {"Every enemy within 40 m dies, through the game's own death.", {nullptr, "Tous les ennemis à moins de 40 m meurent, par la mort du jeu lui-même.", "Jeder Gegner im Umkreis von 40 m stirbt, durch den Tod des Spiels selbst.", "Todos los enemigos a menos de 40 m mueren, con la muerte del propio juego.", "Tutti i nemici entro 40 m muoiono, con la morte del gioco stesso.", "Każdy wróg w promieniu 40 m ginie, przez śmierć samej gry.", "Все враги в радиусе 40 м умирают — по правилам самой игры.", "40m以内のすべての敵が、ゲーム自身の死亡処理で倒れる。", "40m 안의 모든 적이 게임 자체의 사망 처리로 죽습니다.", "40米内的所有敌人死亡，按游戏自身的死亡处理。"}},
    {"Characters killed nearby: {}", {nullptr, "Personnages tués à proximité : {}", "In der Nähe getötete Figuren: {}", "Personajes muertos cerca: {}", "Personaggi uccisi nelle vicinanze: {}", "Zabite pobliskie postacie: {}", "Убито персонажей рядом: {}", "近くで倒したキャラクター：{}", "근처에서 처치한 캐릭터: {}", "附近被杀死的角色：{}"}},
    {"Enter, then Enter again, adds this amount; another one typed is kept (a negative one takes some away).", {nullptr, "Entrée, puis Entrée encore, ajoute ce montant ; un autre montant tapé est mémorisé (négatif, il en retire).", "Eingabe, dann noch einmal Eingabe, fügt diesen Betrag hinzu; ein anderer eingegebener Betrag wird gemerkt (ein negativer zieht etwas ab).", "Intro y otra vez Intro añade esta cantidad; otra cantidad escrita se recuerda (una negativa quita).", "Invio, poi di nuovo Invio, aggiunge questo importo; un altro importo digitato viene ricordato (uno negativo ne toglie).", "Enter, a potem jeszcze raz Enter dodaje tę kwotę; inna wpisana kwota zostaje zapamiętana (ujemna odejmuje).", "Enter, затем ещё раз Enter добавляет эту сумму; другая введённая сумма запоминается (отрицательная отнимает).", "Enterを2回押すとこの量を追加します。入力した別の量は保持されます（負の値は減らします）。", "Enter를 두 번 누르면 이 양을 추가합니다. 입력한 다른 양은 유지됩니다(음수는 뺍니다).", "按两次 Enter 添加此数量；输入的其他数量会被保留（负数则扣除）。"}},
    {"Enter, then Enter again, adds this amount; another one typed is kept (a negative one takes gold away).", {nullptr, "Entrée, puis Entrée encore, ajoute ce montant ; un autre montant tapé est mémorisé (négatif, il retire de l'or).", "Eingabe, dann erneut Eingabe fügt diesen Betrag hinzu; ein anderer eingegebener Betrag wird gemerkt (ein negativer nimmt Gold weg).", "Intro y otra vez Intro añade esta cantidad; otra cantidad escrita se recuerda (una negativa quita oro).", "Invio, poi di nuovo Invio, aggiunge questo importo; un altro importo digitato viene ricordato (uno negativo toglie oro).", "Enter, a potem znowu Enter, dodaje tę kwotę; inna wpisana kwota zostaje zapamiętana (ujemna zabiera złoto).", "Enter, затем снова Enter добавляет эту сумму; введённая другая сумма запоминается (отрицательная забирает золото).", "Enterを2回押すとこの金額を追加。別の金額を入力すると記憶される（マイナスで減らす）。", "Enter를 두 번 누르면 이 금액을 추가합니다. 다른 금액을 입력하면 기억됩니다(음수는 골드를 뺍니다).", "按两次回车添加此数额；输入的其他数额会被记住（负数会扣除金币）。"}},
    {"Through the game's own console command.", {nullptr, "Par la commande de console du jeu lui-même.", "Über den eigenen Konsolenbefehl des Spiels.", "Mediante el propio comando de consola del juego.", "Tramite il comando da console del gioco stesso.", "Przez własne polecenie konsoli gry.", "Через собственную консольную команду игры.", "ゲーム自身のコンソールコマンドで実行。", "게임 자체의 콘솔 명령으로 실행합니다.", "通过游戏自身的控制台命令。"}},
    {"The game's own value first; another one is set while chosen.", {nullptr, "La valeur du jeu d'abord ; une autre est appliquée tant qu'elle est choisie.", "Zuerst der Wert des Spiels; ein anderer gilt, solange er gewählt ist.", "Primero el valor del juego; otro se aplica mientras esté elegido.", "Prima il valore del gioco; un altro vale finché è scelto.", "Najpierw wartość gry; inna obowiązuje, dopóki jest wybrana.", "Сначала значение игры; другое действует, пока выбрано.", "最初はゲーム本来の値。別の値は選んでいる間だけ適用される。", "먼저 게임 기본값; 다른 값은 선택한 동안 적용됩니다.", "首先是游戏原值；其他值在选中期间生效。"}},
    {"Miscellaneous", {nullptr, "Divers", "Verschiedenes", "Varios", "Varie", "Różne", "Разное", "その他", "기타", "杂项"}},
    {"Enter, then Enter again, gives this amount; another one typed is kept.", {nullptr, "Entrée, puis Entrée encore, donne ce montant ; un autre montant tapé est mémorisé.", "Eingabe, dann erneut Eingabe gibt diesen Betrag; ein anderer eingegebener Betrag wird gemerkt.", "Intro y otra vez Intro da esta cantidad; otra cantidad escrita se recuerda.", "Invio, poi di nuovo Invio, dà questo importo; un altro importo digitato viene ricordato.", "Enter, a potem znowu Enter, daje tę wartość; inna wpisana wartość zostaje zapamiętana.", "Enter, затем снова Enter даёт это количество; введённое другое количество запоминается.", "Enterを2回押すとこの量を与える。別の量を入力すると記憶される。", "Enter를 두 번 누르면 이 양을 줍니다. 다른 양을 입력하면 기억됩니다.", "按两次回车给予此数量；输入的其他数量会被记住。"}},
    {"Overlay", {nullptr, "Superposition", "Overlay", "Superposición", "Sovrimpressione", "Nakładka", "Наложение", "オーバーレイ", "오버레이", "叠加层"}},
    {"Marks around you, menu closed", {nullptr, "Repères autour de vous, menu fermé", "Markierungen um dich, Menü geschlossen", "Marcas a tu alrededor, menú cerrado", "Segni intorno a te, menu chiuso", "Znaczniki wokół ciebie, menu zamknięte", "Метки вокруг вас, меню закрыто", "周囲の目印（メニューを閉じた状態）", "주변 표시, 메뉴 닫힘", "周围的标记，菜单关闭时"}},
    {"Show the overlay", {nullptr, "Afficher la superposition", "Overlay anzeigen", "Mostrar la superposición", "Mostra la sovrimpressione", "Pokaż nakładkę", "Показывать наложение", "オーバーレイを表示", "오버레이 표시", "显示叠加层"}},
    {"Markers over what is switched on below, while the menu is closed.", {nullptr, "Des repères sur ce qui est activé ci-dessous, menu fermé.", "Markierungen über dem, was unten eingeschaltet ist, bei geschlossenem Menü.", "Marcadores sobre lo que se activa abajo, con el menú cerrado.", "Indicatori su ciò che è attivato qui sotto, a menu chiuso.", "Znaczniki nad tym, co włączono poniżej, przy zamkniętym menu.", "Метки над тем, что включено ниже, пока меню закрыто.", "下でオンにしたものに、メニューを閉じている間目印を付ける。", "메뉴가 닫혀 있을 때 아래에서 켠 항목 위에 표시합니다.", "菜单关闭时，在下方开启的项目上显示标记。"}},
    {"Marked when it is near.", {nullptr, "Signalé quand il est proche.", "Markiert, wenn es nah ist.", "Marcado cuando está cerca.", "Segnalato quando è vicino.", "Oznaczane, gdy jest blisko.", "Отмечается, когда рядом.", "近くにあると目印が付く。", "가까이 있으면 표시됩니다.", "靠近时会被标记。"}},
    {"Damage", {nullptr, "Dégâts", "Schaden", "Daño", "Danni", "Obrażenia", "Урон", "ダメージ", "피해", "伤害"}},
    {"Arrows at the screen's edge", {nullptr, "Flèches au bord de l'écran", "Pfeile am Bildschirmrand", "Flechas en el borde de la pantalla", "Frecce al bordo dello schermo", "Strzałki na krawędzi ekranu", "Стрелки у края экрана", "画面端の矢印", "화면 가장자리 화살표", "屏幕边缘箭头"}},
    {"What is out of view shows as an arrow, where to turn.", {nullptr, "Ce qui est hors du champ de vision apparaît comme une flèche, vers où se tourner.", "Was außer Sicht ist, erscheint als Pfeil in die Richtung, in die man sich drehen muss.", "Lo que está fuera de la vista aparece como una flecha hacia donde girar.", "Ciò che è fuori vista appare come una freccia verso cui girarsi.", "To, co poza polem widzenia, pojawia się jako strzałka wskazująca, gdzie się obrócić.", "То, что вне поля зрения, показано стрелкой — куда повернуться.", "視界の外にあるものは、向くべき方向の矢印で示される。", "시야 밖에 있는 것은 돌아볼 방향의 화살표로 표시됩니다.", "视野外的物体以箭头显示应转向的方向。"}},
    {"Treasure detector", {nullptr, "Détecteur de trésors", "Schatzdetektor", "Detector de tesoros", "Rilevatore di tesori", "Wykrywacz skarbów", "Детектор сокровищ", "宝探知機", "보물 탐지기", "宝藏探测器"}},
    {"Beeps faster and higher as you near the closest treasure, within 30 m.", {nullptr, "Bipe plus vite et plus aigu à l'approche du trésor le plus proche, dans un rayon de 30 m.", "Piept schneller und höher, je näher du dem nächsten Schatz kommst, im Umkreis von 30 m.", "Pita más rápido y más agudo al acercarte al tesoro más cercano, en un radio de 30 m.", "Emette bip più rapidi e acuti avvicinandoti al tesoro più vicino, entro 30 m.", "Pika szybciej i wyżej, gdy zbliżasz się do najbliższego skarbu, w promieniu 30 m.", "Пищит чаще и выше по мере приближения к ближайшему сокровищу в радиусе 30 м.", "30m以内で、最も近い宝に近づくほど速く高く鳴る。", "30m 이내에서 가장 가까운 보물에 다가갈수록 더 빠르고 높게 울립니다.", "靠近30米内最近的宝藏时，提示音更快更高。"}},
    {"Range", {nullptr, "Portée", "Reichweite", "Alcance", "Portata", "Zasięg", "Дальность", "範囲", "범위", "范围"}},
    {"How far around you things are marked.", {nullptr, "Jusqu'à quelle distance autour de vous les choses sont signalées.", "Wie weit um dich herum Dinge markiert werden.", "Hasta qué distancia a tu alrededor se marcan las cosas.", "Fino a che distanza intorno a te vengono segnalate le cose.", "Jak daleko wokół ciebie rzeczy są oznaczane.", "На каком расстоянии вокруг вас отмечаются предметы.", "周囲どこまでの距離に目印を付けるか。", "주변 어느 거리까지 표시할지.", "在你周围多远范围内标记。"}},
    {"Minimum value", {nullptr, "Valeur minimale", "Mindestwert", "Valor mínimo", "Valore minimo", "Minimalna wartość", "Минимальная ценность", "最低価値", "최소 가치", "最低价值"}},
    {"Items worth less are not marked.", {nullptr, "Les objets qui valent moins ne sont pas signalés.", "Weniger wertvolle Gegenstände werden nicht markiert.", "Los objetos de menor valor no se marcan.", "Gli oggetti di valore inferiore non vengono segnalati.", "Tańsze przedmioty nie są oznaczane.", "Менее ценные предметы не отмечаются.", "それより価値の低いアイテムには目印を付けない。", "더 낮은 가치의 아이템은 표시하지 않습니다.", "价值更低的物品不会被标记。"}},
    {"Any", {nullptr, "Tous", "Alle", "Cualquiera", "Qualsiasi", "Dowolna", "Любая", "すべて", "전체", "任意"}},
    {"Theft", {nullptr, "Vol", "Diebstahl", "Robo", "Furto", "Kradzież", "Кража", "窃盗", "절도", "偷窃"}},
    {"Locked", {nullptr, "Verrouillé", "Verschlossen", "Cerrado", "Chiuso a chiave", "Zamknięte", "Заперто", "施錠", "잠김", "已上锁"}},
    {"Map marker", {nullptr, "Repère de la carte", "Kartenmarkierung", "Marcador del mapa", "Segnalino della mappa", "Znacznik na mapie", "Отметка на карте", "マップのマーカー", "지도 표시", "地图标记"}},
    {"The marker set on the game's map: its distance, and an arrow toward it when out of view.", {nullptr, "Le repère posé sur la carte du jeu : sa distance, et une flèche vers lui quand il est hors champ.", "Die Markierung auf der Karte des Spiels: ihre Entfernung und ein Pfeil zu ihr, wenn sie außer Sicht ist.", "El marcador puesto en el mapa del juego: su distancia y una flecha hacia él cuando está fuera de vista.", "Il segnalino posto sulla mappa del gioco: la sua distanza e una freccia verso di esso quando è fuori vista.", "Znacznik ustawiony na mapie gry: jego odległość i strzałka w jego stronę, gdy jest poza polem widzenia.", "Отметка на карте игры: расстояние до неё и стрелка к ней, когда она вне поля зрения.", "ゲームのマップに置いたマーカー：距離と、視界外のときはその方向の矢印。", "게임 지도에 둔 표시: 거리, 그리고 시야 밖일 때 그쪽을 가리키는 화살표.", "游戏地图上设置的标记：其距离，以及不在视野内时指向它的箭头。"}},
    {"Radar / minimap", {nullptr, "Radar / minicarte", "Radar / Minikarte", "Radar / minimapa", "Radar / minimappa", "Radar / minimapa", "Радар / миникарта", "レーダー / ミニマップ", "레이더 / 미니맵", "雷达 / 小地图"}},
    {"A small map of your surroundings at the edge of the screen: a radar (the view's direction up), or the game's own map (minimap, centred on you).", {nullptr, "Une petite carte de ce qui vous entoure au bord de l'écran : un radar (direction du regard vers le haut) ou la carte du jeu (minicarte, centrée sur vous).", "Eine kleine Karte deiner Umgebung am Bildschirmrand: ein Radar (Blickrichtung nach oben) oder die Karte des Spiels (Minikarte, auf dich zentriert).", "Un pequeño mapa de tus alrededores en el borde de la pantalla: un radar (dirección de la vista hacia arriba) o el mapa del juego (minimapa, centrado en ti).", "Una piccola mappa di ciò che ti circonda sul bordo dello schermo: un radar (direzione dello sguardo in alto) o la mappa del gioco (minimappa, centrata su di te).", "Mała mapa twojego otoczenia przy krawędzi ekranu: radar (kierunek patrzenia u góry) lub mapa gry (minimapa, wyśrodkowana na tobie).", "Маленькая карта окрестностей у края экрана: радар (направление взгляда вверху) или карта игры (миникарта, по центру на вас).", "周囲の様子を画面の端に小さく表示：レーダー（視線の方向が上）か、ゲーム本来の地図（ミニマップ、あなたを中心に）。", "주변을 화면 가장자리에 작게 표시: 레이더(시선 방향이 위) 또는 게임 본래의 지도(미니맵, 당신 중심).", "在屏幕边缘显示周围的小地图：雷达（视线方向朝上）或游戏本身的地图（小地图，以你为中心）。"}},
    {"Radar", {nullptr, "Radar", "Radar", "Radar", "Radar", "Radar", "Радар", "レーダー", "레이더", "雷达"}},
    {"Minimap", {nullptr, "Minicarte", "Minikarte", "Minimapa", "Minimappa", "Minimapa", "Миникарта", "ミニマップ", "미니맵", "小地图"}},
    {"Minimap zoom", {nullptr, "Zoom de la minicarte", "Minikarte-Zoom", "Zoom del minimapa", "Zoom minimappa", "Powiększenie minimapy", "Масштаб миникарты", "ミニマップのズーム", "미니맵 줌", "小地图缩放"}},
    {"How close the minimap zooms in (minimap only).", {nullptr, "À quel point la minicarte zoome (minicarte seulement).", "Wie nah die Minikarte heranzoomt (nur Minikarte).", "Cuánto se acerca el minimapa (solo minimapa).", "Quanto la minimappa ingrandisce (solo minimappa).", "Jak bardzo minimapa przybliża (tylko minimapa).", "Насколько миникарта приближает (только миникарта).", "ミニマップがどれだけ拡大するか（ミニマップのみ）。", "미니맵이 얼마나 확대되는지 (미니맵 전용).", "小地图放大的程度（仅小地图）。"}},
    {"Position", {nullptr, "Position", "Position", "Posición", "Posizione", "Pozycja", "Положение", "位置", "위치", "位置"}},
    {"Where on the screen the radar or minimap sits.", {nullptr, "Où se place le radar ou la minicarte à l'écran.", "Wo auf dem Bildschirm das Radar oder die Minikarte sitzt.", "En qué lugar de la pantalla se coloca el radar o el minimapa.", "In quale punto dello schermo sta il radar o la minimappa.", "W którym miejscu ekranu znajduje się radar lub minimapa.", "В каком месте экрана находится радар или миникарта.", "レーダーやミニマップを画面のどこに置くか。", "레이더나 미니맵을 화면 어디에 둘지.", "雷达或小地图放在屏幕的哪个位置。"}},
    {"Top right", {nullptr, "En haut à droite", "Oben rechts", "Arriba a la derecha", "In alto a destra", "Prawy górny", "Сверху справа", "右上", "오른쪽 위", "右上"}},
    {"Top left", {nullptr, "En haut à gauche", "Oben links", "Arriba a la izquierda", "In alto a sinistra", "Lewy górny", "Сверху слева", "左上", "왼쪽 위", "左上"}},
    {"Bottom right", {nullptr, "En bas à droite", "Unten rechts", "Abajo a la derecha", "In basso a destra", "Prawy dolny", "Снизу справа", "右下", "오른쪽 아래", "右下"}},
    {"Bottom left", {nullptr, "En bas à gauche", "Unten links", "Abajo a la izquierda", "In basso a sinistra", "Lewy dolny", "Снизу слева", "左下", "왼쪽 아래", "左下"}},
    {"Middle right", {nullptr, "Milieu droit", "Mitte rechts", "Centro a la derecha", "Al centro a destra", "Prawy środek", "Посередине справа", "右中央", "오른쪽 가운데", "右中"}},
    {"Middle left", {nullptr, "Milieu gauche", "Mitte links", "Centro a la izquierda", "Al centro a sinistra", "Lewy środek", "Посередине слева", "左中央", "왼쪽 가운데", "左中"}},
    {"Session summary", {nullptr, "Bilan de session", "Sitzungsbilanz", "Resumen de la sesión", "Riepilogo della sessione", "Podsumowanie sesji", "Итоги сессии", "セッションのまとめ", "세션 요약", "本次会话总结"}},
    {"What you emptied, gathered and defeated while the overlay was on, and how far you walked.", {nullptr, "Ce que vous avez vidé, cueilli et vaincu pendant que la superposition était active, et la distance parcourue.", "Was du geleert, gesammelt und besiegt hast, während das Overlay aktiv war, und wie weit du gelaufen bist.", "Lo que has vaciado, recolectado y derrotado mientras la superposición estaba activa, y la distancia recorrida.", "Ciò che hai svuotato, raccolto e sconfitto mentre la sovrapposizione era attiva, e la distanza percorsa.", "Co opróżniłeś, zebrałeś i pokonałeś, gdy nakładka była włączona, oraz przebyta odległość.", "Что вы опустошили, собрали и победили, пока наложение было включено, и пройденное расстояние.", "オーバーレイが有効な間に空にした・採取した・倒したものと、歩いた距離。", "오버레이가 켜져 있는 동안 비우고, 채집하고, 처치한 것과 이동한 거리.", "叠加层开启期间清空、采集和击败的内容，以及行走的距离。"}},
    {"Session", {nullptr, "Session", "Sitzung", "Sesión", "Sessione", "Sesja", "Сессия", "セッション", "세션", "会话"}},
    {"Walked", {nullptr, "Parcouru", "Gelaufen", "Recorrido", "Percorso", "Przebyto", "Пройдено", "移動距離", "이동 거리", "行走"}},
    {"Herbalist", {nullptr, "Herboriste", "Kräuterkunde", "Herbolario", "Erborista", "Zielarz", "Травник", "薬草師", "약초꾼", "草药师"}},
    {"The plants and items your known recipes lack are circled in gold.", {nullptr, "Les plantes et objets qui manquent à vos recettes connues sont cerclés d'or.", "Pflanzen und Gegenstände, die deinen bekannten Rezepten fehlen, werden golden umkreist.", "Las plantas y objetos que faltan para tus recetas conocidas se rodean de oro.", "Le piante e gli oggetti che mancano alle tue ricette conosciute sono cerchiati d'oro.", "Rośliny i przedmioty brakujące w znanych przepisach są otoczone złotym kręgiem.", "Растения и предметы, которых не хватает для известных рецептов, обведены золотом.", "既知のレシピに足りない植物やアイテムを金色の輪で囲む。", "알고 있는 제작법에 부족한 식물과 아이템을 금색 원으로 표시합니다.", "已知配方所缺的植物和物品会以金色圆圈标出。"}},
    {"Missing", {nullptr, "Manquant", "Fehlt", "Falta", "Manca", "Brakuje", "Не хватает", "不足", "부족", "缺少"}},
    {"Clear the cache", {nullptr, "Vider le cache", "Cache leeren", "Vaciar la caché", "Svuota la cache", "Wyczyść pamięć podręczną", "Очистить кэш", "キャッシュを消去", "캐시 비우기", "清除缓存"}},
    {"Cache cleared: read again from the game at the next launch", {nullptr, "Cache vidé : relu depuis le jeu au prochain lancement", "Cache geleert: beim nächsten Start neu aus dem Spiel gelesen", "Caché vaciada: se vuelve a leer del juego en el próximo inicio", "Cache svuotata: riletta dal gioco al prossimo avvio", "Pamięć podręczna wyczyszczona: odczytana ponownie z gry przy następnym uruchomieniu", "Кэш очищен: будет заново прочитан из игры при следующем запуске", "キャッシュを消去しました：次回起動時にゲームから再読み込みします", "캐시를 비웠습니다: 다음 실행 때 게임에서 다시 읽습니다", "缓存已清除：下次启动时将从游戏重新读取"}},
    {"What modules read from the game once and keep (the item catalog). Emptied by itself when the game is updated.", {nullptr, "Ce que les modules lisent une fois dans le jeu et gardent (le catalogue des objets). Vidé tout seul quand le jeu est mis à jour.", "Was Module einmal aus dem Spiel lesen und behalten (der Gegenstandskatalog). Wird bei einem Spielupdate von selbst geleert.", "Lo que los módulos leen una vez del juego y conservan (el catálogo de objetos). Se vacía solo cuando el juego se actualiza.", "Ciò che i moduli leggono una volta dal gioco e conservano (il catalogo degli oggetti). Si svuota da sola quando il gioco viene aggiornato.", "To, co moduły odczytują raz z gry i zachowują (katalog przedmiotów). Czyszczona samoczynnie po aktualizacji gry.", "То, что модули однажды читают из игры и сохраняют (каталог предметов). Очищается сам при обновлении игры.", "モジュールがゲームから一度読み込んで保持するもの（アイテムカタログ）。ゲームの更新時に自動で消去されます。", "모듈이 게임에서 한 번 읽어 보관하는 것(아이템 목록). 게임이 업데이트되면 저절로 비워집니다.", "模块从游戏中读取一次并保留的内容（物品目录）。游戏更新时会自动清除。"}},
    {"Threat alert", {nullptr, "Alerte de menace", "Bedrohungsalarm", "Alerta de amenaza", "Allarme minaccia", "Alarm zagrożenia", "Сигнал угрозы", "脅威アラート", "위협 경보", "威胁警报"}},
    {"An enemy within 20 m: two low beeps and a red warning at the top of the screen.", {nullptr, "Un ennemi à moins de 20 m : deux bips graves et un avertissement rouge en haut de l'écran.", "Ein Feind näher als 20 m: zwei tiefe Pieptöne und eine rote Warnung oben am Bildschirm.", "Un enemigo a menos de 20 m: dos pitidos graves y un aviso rojo en la parte superior de la pantalla.", "Un nemico entro 20 m: due bip gravi e un avviso rosso in cima allo schermo.", "Wróg bliżej niż 20 m: dwa niskie sygnały i czerwone ostrzeżenie u góry ekranu.", "Враг ближе 20 м: два низких сигнала и красное предупреждение вверху экрана.", "20 m以内に敵：低いビープ音2回と画面上部の赤い警告。", "20m 이내의 적: 낮은 경고음 두 번과 화면 위쪽의 빨간 경고.", "20 米内有敌人：两声低沉的提示音，屏幕顶部显示红色警告。"}},
    {"Enemy near", {nullptr, "Ennemi proche", "Feind in der Nähe", "Enemigo cerca", "Nemico vicino", "Wróg w pobliżu", "Враг рядом", "敵が接近", "적 접근", "敌人靠近"}},
    {"Summon", {nullptr, "Invocation", "Beschwören", "Invocar", "Evoca", "Przywołaj", "Призыв", "召喚", "소환", "召唤"}},
    {"Creatures summoned: {}", {nullptr, "Créatures invoquées : {}", "Beschworene Kreaturen: {}", "Criaturas invocadas: {}", "Creature evocate: {}", "Przywołane stworzenia: {}", "Призвано существ: {}", "召喚したクリーチャー：{}", "소환한 생물: {}", "已召唤的生物：{}"}},
    {"The character has just arrived: try again in a few seconds", {nullptr, "Le personnage vient d'arriver : réessayez dans quelques secondes", "Die Figur ist gerade erst angekommen: in ein paar Sekunden erneut versuchen", "El personaje acaba de llegar: inténtalo de nuevo en unos segundos", "Il personaggio è appena arrivato: riprova tra qualche secondo", "Postać właśnie się pojawiła: spróbuj ponownie za kilka sekund", "Персонаж только что появился: попробуйте снова через несколько секунд", "キャラクターが到着したばかりです。数秒後にもう一度お試しください", "캐릭터가 방금 도착했습니다. 몇 초 후에 다시 시도하세요", "角色刚刚到达：请几秒后再试"}},
    {"Summoned: {}", {nullptr, "Invoqué : {}", "Beschworen: {}", "Invocado: {}", "Evocato: {}", "Przywołano: {}", "Призвано: {}", "召喚しました: {}", "소환함: {}", "已召唤：{}"}},
    {"Comes where you look, made as the game's own creatures are: their own behavior.", {nullptr, "Arrive là où vous regardez, créé comme les créatures du jeu : avec leur propre comportement.", "Erscheint, wo Sie hinsehen, so erschaffen wie die Kreaturen des Spiels: mit ihrem eigenen Verhalten.", "Aparece donde miras, creado como las criaturas del juego: con su propio comportamiento.", "Appare dove guardi, creato come le creature del gioco: con il loro comportamento.", "Pojawia się tam, gdzie patrzysz, stworzony jak stworzenia gry: z własnym zachowaniem.", "Появляется там, куда вы смотрите, созданный как существа игры: со своим поведением.", "見ている場所に、ゲーム自身の生き物と同じく作られて現れる：固有の行動を持つ。", "바라보는 곳에 게임 자체의 생물처럼 만들어져 나타납니다: 고유한 행동을 합니다.", "出现在你注视的地方，如游戏自身的生物一样生成：拥有其自身的行为。"}},
    {"Summoned: {}", {nullptr, "Invoqué : {}", "Beschworen: {}", "Invocado: {}", "Evocato: {}", "Przywołano: {}", "Призвано: {}", "召喚しました：{}", "소환됨: {}", "已召唤：{}"}},
    {"{} cannot be summoned", {nullptr, "{} ne peut pas être invoqué", "{} kann nicht beschworen werden", "No se puede invocar {}", "Impossibile evocare {}", "Nie można przywołać: {}", "Невозможно призвать: {}", "{} は召喚できません", "{}을(를) 소환할 수 없습니다", "无法召唤 {}"}},
    {"Beasts", {nullptr, "Bêtes", "Bestien", "Bestias", "Bestie", "Bestie", "Звери", "獣", "짐승", "野兽"}},
    {"Cars", {nullptr, "Voitures", "Autos", "Coches", "Auto", "Samochody", "Машины", "車", "자동차", "汽车"}},
    {"Motorcycles", {nullptr, "Motos", "Motorräder", "Motos", "Moto", "Motocykle", "Мотоциклы", "バイク", "오토바이", "摩托车"}},
    {"Characters", {nullptr, "Personnages", "Figuren", "Personajes", "Personaggi", "Postacie", "Персонажи", "キャラクター", "캐릭터", "角色"}},
    {"Reading the garage", {nullptr, "Lecture du garage", "Garage wird gelesen", "Leyendo el garaje", "Lettura del garage", "Odczyt garażu", "Чтение гаража", "ガレージを読み込み中", "차고 읽는 중", "正在读取车库"}},
    {"Comes to you from the nearest road, as with the game's own call key.", {nullptr,
        "Arrive vers vous depuis la route la plus proche, comme avec la touche d'appel du jeu.",
        "Kommt von der nächsten Straße zu dir, wie mit der Ruftaste des Spiels.",
        "Llega hasta ti desde la carretera más cercana, como con la tecla de llamada del juego.",
        "Arriva da te dalla strada più vicina, come con il tasto di chiamata del gioco.",
        "Przyjeżdża do ciebie z najbliższej drogi, jak klawiszem przywołania w grze.", "Едет к вам с ближайшей дороги, как по клавише вызова в игре.",
        "ゲームの呼び出しキーと同じく、最寄りの道路からやって来ます。", "게임의 호출 키처럼 가장 가까운 도로에서 다가옵니다.", "像游戏自带的呼叫键一样，从最近的道路驶来。"}},
    {"Comes a few metres behind you.", {nullptr, "Apparaît à quelques mètres derrière vous.", "Erscheint ein paar Meter hinter dir.", "Aparece a unos metros detrás de ti.",
                                        "Compare a pochi metri dietro di te.", "Pojawia się kilka metrów za tobą.", "Появляется в нескольких метрах позади вас.",
                                        "数メートル後ろに現れます。", "몇 미터 뒤에 나타납니다.", "出现在你身后几米处。"}},
    {"Gold to add", {nullptr, "Or à ajouter", "Gold hinzufügen", "Oro que añadir", "Oro da aggiungere", "Złoto do dodania", "Добавить золото", "追加するゴールド", "추가할 골드", "要添加的金币"}},
    {"Go to the map marker", {nullptr, "Aller au repère de la carte", "Zur Kartenmarkierung", "Ir al marcador del mapa", "Vai al segnalino della mappa", "Idź do znacznika na mapie", "К отметке на карте", "マップのマーカーへ移動", "지도 표시로 이동", "前往地图标记"}},
    {"To the marker set on the game's map, on the ground there.", {nullptr, "Jusqu'au repère posé sur la carte du jeu, au sol à cet endroit.", "Zur Markierung auf der Karte des Spiels, dort auf dem Boden.", "Hasta el marcador puesto en el mapa del juego, sobre el suelo de allí.", "Fino al segnalino posto sulla mappa del gioco, a terra in quel punto.", "Do znacznika ustawionego na mapie gry, na ziemi w tym miejscu.", "К отметке на карте игры, на землю в этом месте.", "ゲームのマップに置いたマーカーの地点の地面へ。", "게임 지도에 둔 표시 위치의 땅 위로.", "前往游戏地图上设置的标记处的地面。"}},
    {"To the known place nearest the marker set on the game's map: a travel point, a treasure. The toast says how far.", {nullptr, "Jusqu'au lieu connu le plus proche du repère posé sur la carte du jeu : un point de voyage, un trésor. Le message dit à quelle distance.", "Zum bekannten Ort, der der Markierung auf der Karte des Spiels am nächsten liegt: ein Reisepunkt, ein Schatz. Die Meldung nennt die Entfernung.", "Hasta el lugar conocido más cercano al marcador puesto en el mapa del juego: un punto de viaje, un tesoro. El mensaje dice a qué distancia.", "Fino al luogo noto più vicino al segnalino posto sulla mappa del gioco: un punto di viaggio, un tesoro. Il messaggio dice a che distanza.", "Do znanego miejsca najbliżej znacznika ustawionego na mapie gry: punktu podróży, skarbu. Komunikat podaje odległość.", "К известному месту, ближайшему к отметке на карте игры: точке перемещения, сокровищу. Сообщение укажет расстояние.", "ゲームのマップに置いたマーカーに最も近い既知の場所(移動地点や宝)へ。距離はメッセージに表示。", "게임 지도에 둔 표시에서 가장 가까운 알려진 장소(이동 지점, 보물)로. 거리는 메시지에 표시됩니다.", "前往离游戏地图标记最近的已知地点：传送点或宝藏。提示会显示距离。"}},
    {"{} ({} m from the marker)", {nullptr, "{} (à {} m du repère)", "{} ({} m von der Markierung)", "{} (a {} m del marcador)", "{} (a {} m dal segnalino)", "{} ({} m od znacznika)", "{} ({} м от отметки)", "{}(マーカーから{} m)", "{} (표시에서 {} m)", "{}（距标记 {} 米）"}},
    {"The map is being read: try again in a moment", {nullptr, "Lecture de la carte en cours : réessayez dans un instant", "Die Karte wird gelesen: gleich noch einmal versuchen", "Leyendo el mapa: inténtalo de nuevo en un momento", "Lettura della mappa in corso: riprova tra un momento", "Trwa odczyt mapy: spróbuj za chwilę", "Карта читается: попробуйте чуть позже", "マップを読み込み中です。少し待ってからもう一度お試しください", "지도를 읽는 중입니다. 잠시 후 다시 시도하세요", "正在读取地图：请稍后再试"}},
    {"No marker on the map", {nullptr, "Aucun repère sur la carte", "Keine Markierung auf der Karte", "No hay marcador en el mapa", "Nessun segnalino sulla mappa", "Brak znacznika na mapie", "На карте нет отметки", "マップにマーカーがない", "지도에 표시가 없습니다", "地图上没有标记"}},
    {"Could not go to the map marker", {nullptr, "Impossible d'aller au repère de la carte", "Kartenmarkierung nicht erreichbar", "No se pudo ir al marcador del mapa", "Impossibile andare al segnalino della mappa", "Nie można dojść do znacznika na mapie", "Не удалось переместиться к отметке", "マップのマーカーへ移動できない", "지도 표시로 이동할 수 없습니다", "无法前往地图标记"}},
    {"Teleported to the map marker", {nullptr, "Téléporté au repère de la carte", "Zur Kartenmarkierung teleportiert", "Teletransportado al marcador del mapa", "Teletrasportato al segnalino della mappa", "Teleportowano do znacznika na mapie", "Перемещение к отметке на карте", "マップのマーカーへ移動した", "지도 표시로 이동했습니다", "已传送到地图标记"}},
    {"Unlimited item use", {nullptr, "Utilisation illimitée d'objets", "Unbegrenzte Gegenstandsnutzung", "Uso ilimitado de objetos",
                            "Uso illimitato degli oggetti", "Nieograniczone używanie przedmiotów", "Неограниченное использование предметов",
                            "アイテム使用無制限", "무제한 아이템 사용", "物品无限使用"}},
    {"Every character the game has, the ones that appear later too.", {nullptr, "Tous les personnages du jeu, y compris ceux qui apparaissent ensuite.", "Alle Figuren des Spiels, auch die später erscheinenden.", "Todos los personajes del juego, también los que aparezcan después.", "Tutti i personaggi del gioco, anche quelli che compaiono dopo.", "Wszystkie postacie w grze, także te, które pojawią się później.", "Все персонажи игры, в том числе появившиеся позже.", "ゲーム内のすべてのキャラクター（後から現れるものも含む）。", "게임의 모든 캐릭터, 나중에 나타나는 캐릭터도 포함합니다.", "游戏中的所有角色，包括之后出现的角色。"}},
    {"Shortcut: {}, menu closed", {nullptr, "Raccourci : {}, menu fermé", "Tastenkürzel: {}, bei geschlossenem Menü", "Atajo: {}, con el menú cerrado", "Scorciatoia: {}, a menu chiuso", "Skrót: {}, przy zamkniętym menu", "Горячая клавиша: {}, при закрытом меню", "ショートカット: {}（メニューを閉じた状態）", "단축키: {}, 메뉴가 닫혀 있을 때", "快捷键：{}（菜单关闭时）"}},
    {"Press the shortcut key, with Ctrl, Shift or Alt if wanted. Esc cancels, Delete removes it.", {nullptr, "Appuyez sur la touche du raccourci, avec Ctrl, Maj ou Alt si vous voulez. Échap annule, Suppr l'efface.", "Drücken Sie die Taste für das Kürzel, auf Wunsch mit Strg, Umschalt oder Alt. Esc bricht ab, Entf löscht es.", "Pulse la tecla del atajo, con Ctrl, Mayús o Alt si quiere. Esc cancela, Supr lo borra.", "Premi il tasto della scorciatoia, con Ctrl, Maiusc o Alt se vuoi. Esc annulla, Canc la rimuove.", "Naciśnij klawisz skrótu, z Ctrl, Shift lub Alt, jeśli chcesz. Esc anuluje, Delete usuwa.", "Нажмите клавишу, при желании с Ctrl, Shift или Alt. Esc — отмена, Delete — удалить.", "ショートカットのキーを押してください（Ctrl、Shift、Altとの組み合わせも可）。Escで取り消し、Deleteで削除。", "단축키로 쓸 키를 누르세요. Ctrl, Shift, Alt와 함께 눌러도 됩니다. Esc는 취소, Delete는 삭제입니다.", "请按下快捷键，可配合 Ctrl、Shift 或 Alt。Esc 取消，Delete 删除。"}},
    {"Pin", {nullptr, "Épingler", "Anheften", "Fijar", "Fissa", "Przypnij", "Закрепить", "ピン留め", "고정", "固定"}},
    {"Pinned: shown over the game, menu closed", {nullptr, "Épinglée : affichée par-dessus le jeu, menu fermé", "Angeheftet: über dem Spiel angezeigt, bei geschlossenem Menü", "Fijada: se muestra sobre el juego con el menú cerrado", "Fissata: mostrata sopra il gioco a menu chiuso", "Przypięta: widoczna nad grą przy zamkniętym menu", "Закреплено: показывается поверх игры при закрытом меню", "ピン留め中：メニューを閉じるとゲーム上に表示", "고정됨: 메뉴가 닫혀 있을 때 게임 위에 표시", "已固定：菜单关闭时显示在游戏画面上"}},
    {"Pinned options: {} at most", {nullptr, "Options épinglées : {} au plus", "Angeheftete Optionen: höchstens {}", "Opciones fijadas: {} como máximo", "Opzioni fissate: al massimo {}", "Przypięte opcje: najwyżej {}", "Закреплённых параметров: не более {}", "ピン留めできるのは最大{}個", "고정 옵션: 최대 {}개", "固定选项：最多 {} 个"}},
    {"One section open at a time", {nullptr, "Une seule section ouverte à la fois", "Nur ein Bereich gleichzeitig offen", "Solo una sección abierta a la vez", "Una sola sezione aperta alla volta", "Tylko jedna sekcja otwarta naraz", "Только один раздел открыт", "一度に開くセクションは1つ", "한 번에 한 섹션만 열기", "一次只展开一个部分"}},
    {"On pages split into sections, opening one closes the others.", {nullptr, "Sur les pages découpées en sections, en ouvrir une ferme les autres.", "Auf Seiten mit Bereichen schließt das Öffnen eines Bereichs die anderen.", "En las páginas divididas en secciones, abrir una cierra las demás.", "Nelle pagine divise in sezioni, aprirne una chiude le altre.", "Na stronach podzielonych na sekcje otwarcie jednej zamyka pozostałe.", "На страницах с разделами открытие одного закрывает остальные.", "セクションに分かれたページで、1つを開くと他は閉じます。", "섹션으로 나뉜 페이지에서 하나를 열면 나머지는 닫힙니다.", "在分为多个部分的页面上，展开一个会收起其他部分。"}},
    {"Other", {nullptr, "Autres", "Sonstiges", "Otros", "Altro", "Inne", "Прочее", "その他", "기타", "其他"}},
    {"{} on", {nullptr, "{} activées", "{} an", "{} activadas", "{} attive", "{} włączone", "{} вкл.", "{} 件オン", "{}개 켜짐", "{} 项开启"}},
    {"Text size", {nullptr, "Taille du texte", "Textgröße", "Tamaño del texto", "Dimensione del testo", "Rozmiar tekstu", "Размер текста", "文字サイズ", "글자 크기", "文字大小"}},
    {"Everything in the menu larger: the sections become icons, fewer rows show at once.", {nullptr, "Tout le menu en plus grand : les sections deviennent des icônes, moins de lignes à la fois.", "Das ganze Menü größer: die Bereiche werden zu Symbolen, weniger Zeilen auf einmal.", "Todo el menú más grande: las secciones pasan a ser iconos, se ven menos filas a la vez.", "Tutto il menu più grande: le sezioni diventano icone, meno righe alla volta.", "Całe menu większe: sekcje stają się ikonami, mniej wierszy naraz.", "Всё меню крупнее: разделы становятся значками, одновременно видно меньше строк.", "メニュー全体を大きく表示します。セクションはアイコンになり、一度に見える行は少なくなります。", "메뉴 전체를 크게 표시합니다. 섹션은 아이콘이 되고, 한 번에 보이는 줄이 줄어듭니다.", "整个菜单放大：各部分变为图标，一次显示的行数更少。"}},
    {"Pinned options in game", {nullptr, "Options épinglées en jeu", "Angeheftete Optionen im Spiel", "Opciones fijadas en el juego", "Opzioni fissate in gioco", "Przypięte opcje w grze", "Закреплённые параметры в игре", "ゲーム中のピン留めオプション", "게임 중 고정 옵션", "游戏中的固定选项"}},
    {"The options pinned with P, at the top left while playing.", {nullptr, "Les options épinglées avec P, en haut à gauche pendant le jeu.", "Die mit P angehefteten Optionen, oben links während des Spiels.", "Las opciones fijadas con P, arriba a la izquierda mientras juegas.", "Le opzioni fissate con P, in alto a sinistra durante il gioco.", "Opcje przypięte klawiszem P, w lewym górnym rogu podczas gry.", "Параметры, закреплённые клавишей P, вверху слева во время игры.", "Pでピン留めしたオプションを、プレイ中に左上に表示します。", "P로 고정한 옵션을 플레이 중 왼쪽 위에 표시합니다.", "用 P 固定的选项，游戏时显示在左上角。"}},
    {"Game speed", {nullptr, "Vitesse du jeu", "Spielgeschwindigkeit", "Velocidad del juego", "Velocità di gioco", "Szybkość gry", "Скорость игры", "ゲーム速度", "게임 속도", "游戏速度"}},
    {"Slows the whole game down or speeds it up. Set again after each load.", {nullptr, "Ralentit ou accélère tout le jeu. Réappliquée après chaque chargement.", "Verlangsamt oder beschleunigt das ganze Spiel. Nach jedem Laden erneut gesetzt.", "Ralentiza o acelera todo el juego. Se vuelve a aplicar tras cada carga.", "Rallenta o accelera tutto il gioco. Riapplicata dopo ogni caricamento.", "Spowalnia lub przyspiesza całą grę. Ustawiana ponownie po każdym wczytaniu.", "Замедляет или ускоряет всю игру. Применяется заново после каждой загрузки.", "ゲーム全体を遅く・速くします。ロードのたびに再設定されます。", "게임 전체를 느리게 또는 빠르게 합니다. 불러올 때마다 다시 적용됩니다.", "让整个游戏变慢或变快。每次读档后重新应用。"}},
    {"The game's own values times the factor chosen, after each load too; ×1 gives them back.", {nullptr, "Les valeurs propres du jeu multipliées par le facteur choisi, après chaque chargement aussi ; ×1 les rend.", "Die eigenen Werte des Spiels mal dem gewählten Faktor, auch nach jedem Laden; ×1 gibt sie zurück.", "Los valores propios del juego por el factor elegido, también tras cada carga; ×1 los devuelve.", "I valori propri del gioco per il fattore scelto, anche dopo ogni caricamento; ×1 li ripristina.", "Własne wartości gry razy wybrany mnożnik, także po każdym wczytaniu; ×1 je przywraca.", "Собственные значения игры, умноженные на выбранный множитель, и после каждой загрузки; ×1 их возвращает.", "ゲーム本来の値に選んだ倍率を掛けます。ロード後も同様。x1で元に戻ります。", "게임 고유의 값에 선택한 배율을 곱합니다. 불러온 뒤에도 같습니다. x1이면 원래대로 돌아갑니다.", "游戏自身的数值乘以所选倍率，每次读档后也是；×1 恢复原值。"}},
    {"Logo at the title screen", {nullptr, "Logo à l'écran titre", "Logo im Titelbildschirm", "Logo en la pantalla de título", "Logo nella schermata del titolo", "Logo na ekranie tytułowym", "Логотип на титульном экране", "タイトル画面のロゴ", "타이틀 화면 로고", "标题画面的标志"}},
    {"Pausewand's logo at the top right of the game's title screen, before a save is loaded.", {nullptr, "Le logo de Pausewand en haut à droite de l'écran titre du jeu, avant de charger une sauvegarde.", "Das Logo von Pausewand oben rechts im Titelbildschirm des Spiels, bevor ein Spielstand geladen ist.", "El logo de Pausewand arriba a la derecha de la pantalla de título del juego, antes de cargar una partida.", "Il logo di Pausewand in alto a destra nella schermata del titolo del gioco, prima di caricare un salvataggio.", "Logo Pausewand w prawym górnym rogu ekranu tytułowego gry, przed wczytaniem zapisu.", "Логотип Pausewand в правом верхнем углу титульного экрана игры, до загрузки сохранения.", "セーブデータをロードする前の、ゲームのタイトル画面右上に表示されるPausewandのロゴ。", "저장 파일을 불러오기 전, 게임 타이틀 화면 오른쪽 위에 표시되는 Pausewand 로고입니다.", "读取存档前，在游戏标题画面右上角显示 Pausewand 的标志。"}},
    {"Save this position", {nullptr, "Enregistrer cette position", "Diese Position speichern", "Guardar esta posición", "Salva questa posizione", "Zapisz tę pozycję", "Сохранить эту позицию", "この位置を保存", "이 위치 저장", "保存此位置"}},
    {"Where the character stands, kept for this game and its map.", {nullptr, "L'endroit où se tient le personnage, gardé pour ce jeu et sa carte.", "Wo die Figur steht, für dieses Spiel und seine Karte gespeichert.", "Donde está el personaje, guardado para este juego y su mapa.", "Dove si trova il personaggio, salvato per questo gioco e la sua mappa.", "Miejsce, w którym stoi postać, zapisane dla tej gry i jej mapy.", "Где стоит персонаж; сохраняется для этой игры и её карты.", "キャラクターの現在地を、このゲームとマップ用に保存します。", "캐릭터가 서 있는 곳을 이 게임과 맵에 저장합니다.", "角色所在位置，按游戏和地图保存。"}},
    {"Back to the last point", {nullptr, "Retour au dernier point", "Zurück zum letzten Punkt", "Volver al último punto", "Torna all'ultimo punto", "Powrót do ostatniego punktu", "Вернуться в последнюю точку", "最後の地点に戻る", "마지막 지점으로 돌아가기", "返回上一个地点"}},
    {"Where the character was before the last teleport.", {nullptr, "Là où était le personnage avant la dernière téléportation.", "Wo die Figur vor dem letzten Teleport war.", "Donde estaba el personaje antes del último teletransporte.", "Dove si trovava il personaggio prima dell'ultimo teletrasporto.", "Miejsce, w którym postać była przed ostatnią teleportacją.", "Где был персонаж до последней телепортации.", "最後のテレポート前にキャラクターがいた場所。", "마지막 순간이동 전에 캐릭터가 있던 곳입니다.", "上次传送前角色所在的位置。"}},
    {"Saved positions", {nullptr, "Positions enregistrées", "Gespeicherte Positionen", "Posiciones guardadas", "Posizioni salvate", "Zapisane pozycje", "Сохранённые позиции", "保存した位置", "저장된 위치", "已保存的位置"}},
    {"Saved positions: {}", {nullptr, "Positions enregistrées : {}", "Gespeicherte Positionen: {}", "Posiciones guardadas: {}", "Posizioni salvate: {}", "Zapisane pozycje: {}", "Сохранённые позиции: {}", "保存した位置: {}", "저장된 위치: {}", "已保存的位置：{}"}},
    {"Forget every saved position", {nullptr, "Oublier toutes les positions", "Alle gespeicherten Positionen vergessen", "Olvidar todas las posiciones", "Dimentica tutte le posizioni", "Zapomnij wszystkie pozycje", "Забыть все позиции", "保存した位置をすべて消去", "저장된 위치 모두 지우기", "清除所有已保存的位置"}},
    {"Of every map, in this game.", {nullptr, "De toutes les cartes, dans ce jeu.", "Aller Karten, in diesem Spiel.", "De todos los mapas, en este juego.", "Di tutte le mappe, in questo gioco.", "Ze wszystkich map, w tej grze.", "Со всех карт, в этой игре.", "このゲームのすべてのマップ。", "이 게임의 모든 맵.", "本游戏的所有地图。"}},
    {"Position saved: {}", {nullptr, "Position enregistrée : {}", "Position gespeichert: {}", "Posición guardada: {}", "Posizione salvata: {}", "Zapisano pozycję: {}", "Позиция сохранена: {}", "位置を保存: {}", "위치 저장됨: {}", "已保存位置：{}"}},
    {"The position could not be read", {nullptr, "Impossible de lire la position", "Die Position konnte nicht gelesen werden", "No se pudo leer la posición", "Impossibile leggere la posizione", "Nie można odczytać pozycji", "Не удалось прочитать позицию", "位置を読み取れませんでした", "위치를 읽을 수 없습니다", "无法读取位置"}},
    {"{} is on another map ({})", {nullptr, "{} est sur une autre carte ({})", "{} liegt auf einer anderen Karte ({})", "{} está en otro mapa ({})", "{} è su un'altra mappa ({})", "{} jest na innej mapie ({})", "{} на другой карте ({})", "{}は別のマップにあります（{}）", "{}은(는) 다른 맵에 있습니다 ({})", "{} 位于其他地图（{}）"}},
    {"Could not go to {}", {nullptr, "Impossible d'aller à {}", "{} konnte nicht erreicht werden", "No se pudo ir a {}", "Impossibile andare a {}", "Nie można przejść do {}", "Не удалось перейти: {}", "{}へ移動できませんでした", "{}(으)로 이동할 수 없습니다", "无法前往 {}"}},
    {"Teleported: {}", {nullptr, "Téléporté : {}", "Teleportiert: {}", "Teletransportado: {}", "Teletrasportato: {}", "Teleportowano: {}", "Телепортация: {}", "テレポート: {}", "순간이동: {}", "已传送：{}"}},
    {"Things to find", {nullptr, "Choses à trouver", "Zu finden", "Por encontrar", "Da trovare", "Do znalezienia", "Что найти", "見つかるもの", "찾을 것", "可寻之物"}},
    {"Points of interest", {nullptr, "Points d'intérêt", "Sehenswürdigkeiten", "Puntos de interés", "Punti d'interesse", "Miejsca warte uwagi", "Интересные места", "注目地点", "관심 지점", "兴趣点"}},
    {"Filters", {nullptr, "Filtres", "Filter", "Filtros", "Filtri", "Filtry", "Фильтры", "フィルター", "필터", "筛选"}},
    {"Filters ({} hidden)", {nullptr, "Filtres ({} masqués)", "Filter ({} ausgeblendet)", "Filtros ({} ocultos)", "Filtri ({} nascosti)", "Filtry ({} ukryte)", "Фильтры (скрыто: {})", "フィルター（{} 件非表示）", "필터 ({}개 숨김)", "筛选（已隐藏 {} 项）"}},
    {"None", {nullptr, "Rien", "Nichts", "Nada", "Niente", "Nic", "Ничего", "なし", "없음", "无"}},
    {"Travel only", {nullptr, "Voyage seul", "Nur Reisen", "Solo viaje", "Solo viaggio", "Tylko podróż", "Только перемещение", "移動のみ", "이동만", "仅传送"}},
    {"Travel", {nullptr, "Voyage", "Reisen", "Viaje", "Viaggio", "Podróż", "Перемещение", "移動", "이동", "传送"}},
    {"Treasures", {nullptr, "Trésors", "Schätze", "Tesoros", "Tesori", "Skarby", "Сокровища", "宝", "보물", "宝物"}},
    {"Items", {nullptr, "Objets", "Gegenstände", "Objetos", "Oggetti", "Przedmioty", "Предметы", "アイテム", "아이템", "物品"}},
    {"Not reachable from here", {nullptr, "Pas accessible d'ici", "Von hier nicht erreichbar", "No accesible desde aquí", "Non raggiungibile da qui", "Niedostępne stąd", "Отсюда недоступно", "ここからは行けません", "여기서는 갈 수 없습니다", "从这里无法前往"}},
    {"Click twice to teleport there", {nullptr, "Double-cliquez pour vous y téléporter", "Doppelklick zum Teleportieren", "Haz doble clic para teletransportarte", "Doppio clic per teletrasportarti", "Kliknij dwukrotnie, by się teleportować", "Дважды щёлкните для телепортации", "ダブルクリックでテレポート", "두 번 클릭해 순간이동", "双击传送到此处"}},
    {"Wheel or + -: zoom", {nullptr, "Molette ou + - : zoom", "Mausrad oder + -: Zoom", "Rueda o + -: zoom", "Rotella o + -: zoom", "Kółko lub + -: przybliżenie", "Колесо или + -: масштаб", "ホイールか + -: ズーム", "휠 또는 + -: 확대", "滚轮或 + -：缩放"}},
    {"Drag or arrows: move", {nullptr, "Glisser ou flèches : déplacer", "Ziehen oder Pfeile: verschieben", "Arrastrar o flechas: mover", "Trascina o frecce: sposta", "Przeciągnij lub strzałki: przesuń", "Перетаскивание или стрелки: сдвиг", "ドラッグか矢印: 移動", "드래그 또는 화살표: 이동", "拖动或方向键：移动"}},
    {"Enter: back to me", {nullptr, "Entrée : revenir à moi", "Eingabe: zu mir zurück", "Intro: volver a mí", "Invio: torna a me", "Enter: wróć do mnie", "Enter: ко мне", "Enter: 自分に戻る", "Enter: 내 위치로", "回车：回到我这里"}},
    {"Tab: layer", {nullptr, "Tab : couche", "Tab: Ebene", "Tab: capa", "Tab: livello", "Tab: warstwa", "Tab: слой", "Tab: レイヤー", "Tab: 레이어", "Tab：图层"}},
    {"Space: filters", {nullptr, "Espace : filtres", "Leertaste: Filter", "Espacio: filtros", "Spazio: filtri", "Spacja: filtry", "Пробел: фильтры", "スペース: フィルター", "스페이스: 필터", "空格：筛选"}},
    {"Hide what is not uncovered yet", {nullptr, "Masquer le non découvert", "Unentdecktes ausblenden", "Ocultar lo no descubierto", "Nascondi il non scoperto", "Ukryj nieodkryte", "Скрыть неоткрытое", "未発見を隠す", "발견하지 않은 곳 숨기기", "隐藏未发现的内容"}},
    {"Right click: route stop", {nullptr, "Clic droit : étape", "Rechtsklick: Wegpunkt", "Clic derecho: etapa", "Clic destro: tappa", "Prawy klik: etap", "Правый клик: точка маршрута", "右クリック: 経由地", "우클릭: 경유지", "右键：路线点"}},
    {"Right click: add to the route", {nullptr, "Clic droit : ajouter à l'itinéraire", "Rechtsklick: zur Route hinzufügen", "Clic derecho: añadir a la ruta", "Clic destro: aggiungi al percorso", "Prawy klik: dodaj do trasy", "Правый клик: добавить в маршрут", "右クリック: ルートに追加", "우클릭: 경로에 추가", "右键：加入路线"}},
    {"Route stop {}: right click to remove it", {nullptr, "Étape {} : clic droit pour la retirer", "Wegpunkt {}: Rechtsklick entfernt ihn", "Etapa {}: clic derecho para quitarla", "Tappa {}: clic destro per toglierla", "Etap {}: prawy klik, by go usunąć", "Точка {}: правый клик, чтобы убрать", "経由地 {}: 右クリックで外す", "경유지 {}: 우클릭으로 제거", "路线点 {}：右键移除"}},
    {"Route stops: {}", {nullptr, "Étapes : {}", "Wegpunkte: {}", "Etapas: {}", "Tappe: {}", "Etapy: {}", "Точки маршрута: {}", "経由地: {}", "경유지: {}", "路线点：{}"}},
    {"Clear", {nullptr, "Effacer", "Löschen", "Borrar", "Cancella", "Wyczyść", "Очистить", "消去", "지우기", "清除"}},
    {"Route done: {} reached", {nullptr, "Itinéraire terminé : {} atteint", "Route fertig: {} erreicht", "Ruta terminada: {} alcanzado", "Percorso finito: {} raggiunto", "Trasa ukończona: osiągnięto {}", "Маршрут пройден: {} достигнуто", "ルート完了: {} に到着", "경로 완료: {} 도착", "路线完成：已到达 {}"}},
    {"{} reached. Next: {}", {nullptr, "{} atteint. Suivant : {}", "{} erreicht. Nächster: {}", "{} alcanzado. Siguiente: {}", "{} raggiunto. Prossimo: {}", "Osiągnięto {}. Następny: {}", "{} достигнуто. Далее: {}", "{} に到着。次: {}", "{} 도착. 다음: {}", "已到达 {}。下一个：{}"}},
    {"Type a name to search the map", {nullptr, "Tapez un nom pour chercher sur la carte", "Einen Namen tippen, um die Karte zu durchsuchen", "Escribe un nombre para buscar en el mapa", "Digita un nome per cercare sulla mappa", "Wpisz nazwę, by szukać na mapie", "Введите название для поиска на карте", "名前を入力してマップを検索", "이름을 입력해 지도에서 검색", "输入名称在地图上搜索"}},
    {"No place of that name here", {nullptr, "Aucun lieu de ce nom ici", "Kein Ort dieses Namens hier", "Ningún lugar con ese nombre aquí", "Nessun luogo con quel nome qui", "Brak miejsca o tej nazwie", "Здесь нет места с таким названием", "その名前の場所はここにありません", "여기에 그 이름의 장소가 없습니다", "这里没有该名称的地点"}},
    {"Dungeon", {nullptr, "Donjon", "Verlies", "Mazmorra", "Dungeon", "Loch", "Подземелье", "ダンジョン", "던전", "地下城"}},
    {"World", {nullptr, "Monde", "Welt", "Mundo", "Mondo", "Świat", "Мир", "ワールド", "월드", "世界"}},
    {"Summoned foes fight at your side", {nullptr, "Ennemis invoqués à vos côtés", "Beschworene Gegner kämpfen an deiner Seite", "Enemigos invocados a tu lado", "Nemici evocati al tuo fianco", "Przywołani wrogowie walczą u twego boku", "Призванные враги сражаются на вашей стороне", "召喚した敵が味方として戦う", "소환한 적이 아군으로 싸움", "召唤的敌人为你而战"}},
    {"The bosses and enemies of the Summon page come as allies; off, they come to fight you.", {nullptr, "Les boss et ennemis de la page Invocation viennent en alliés ; désactivé, ils viennent vous combattre.", "Die Bosse und Gegner der Beschwörungsseite kommen als Verbündete; aus, kommen sie, um gegen dich zu kämpfen.", "Los jefes y enemigos de la página Invocar llegan como aliados; desactivado, vienen a luchar contra ti.", "I boss e i nemici della pagina Evoca arrivano come alleati; disattivato, vengono a combatterti.", "Bossowie i wrogowie ze strony Przywołania przychodzą jako sojusznicy; wyłączone, przychodzą z tobą walczyć.", "Боссы и враги со страницы призыва приходят союзниками; если выключено, они приходят сражаться с вами.", "召喚ページのボスと敵が味方として現れる。オフなら敵として戦いに来る。", "소환 페이지의 보스와 적이 아군으로 옵니다. 끄면 당신과 싸우러 옵니다.", "召唤页面的首领和敌人作为盟友到来；关闭时，它们会来与你战斗。"}},
    {"Reading the bosses and enemies", {nullptr, "Lecture des boss et des ennemis", "Bosse und Gegner werden gelesen", "Leyendo los jefes y enemigos", "Lettura dei boss e dei nemici", "Wczytywanie bossów i wrogów", "Чтение боссов и врагов", "ボスと敵を読み込み中", "보스와 적을 읽는 중", "正在读取首领和敌人"}},
    {"Travel points", {nullptr, "Points de voyage", "Reisepunkte", "Puntos de viaje", "Punti di viaggio", "Punkty podróży", "Точки перемещения", "移動地点", "이동 지점", "传送点"}},
    {"Last point", {nullptr, "Dernier point", "Letzter Punkt", "Último punto", "Ultimo punto", "Ostatni punkt", "Последняя точка", "最後の地点", "마지막 지점", "上一个地点"}},
    {"No last point yet: it is kept at each teleport", {nullptr, "Pas encore de dernier point : il est gardé à chaque téléportation", "Noch kein letzter Punkt: Er wird bei jedem Teleport gespeichert", "Aún no hay último punto: se guarda en cada teletransporte", "Ancora nessun ultimo punto: viene salvato a ogni teletrasporto", "Brak ostatniego punktu: zapisuje się przy każdej teleportacji", "Последней точки пока нет: она сохраняется при каждой телепортации", "最後の地点はまだありません。テレポートのたびに保存されます", "아직 마지막 지점이 없습니다. 순간이동할 때마다 저장됩니다", "还没有上一个地点：每次传送时都会保存"}},
    {"Saved positions forgotten", {nullptr, "Positions oubliées", "Gespeicherte Positionen vergessen", "Posiciones olvidadas", "Posizioni dimenticate", "Zapomniano pozycje", "Позиции забыты", "保存した位置を消去しました", "저장된 위치를 지웠습니다", "已清除保存的位置"}},
    {"Sort", {nullptr, "Trier", "Sortieren", "Ordenar", "Ordina", "Sortuj", "Сортировка", "並べ替え", "정렬", "排序"}},
    {"Sorted by: {}", {nullptr, "Trié par : {}", "Sortiert nach: {}", "Ordenado por: {}", "Ordinato per: {}", "Sortowanie: {}", "Сортировка: {}", "並べ替え: {}", "정렬: {}", "排序：{}"}},
    {"Game order", {nullptr, "Ordre du jeu", "Spielreihenfolge", "Orden del juego", "Ordine del gioco", "Kolejność gry", "Порядок игры", "ゲーム順", "게임 순서", "游戏顺序"}},
    {"Quantity", {nullptr, "Quantité", "Menge", "Cantidad", "Quantità", "Ilość", "Количество", "数量", "수량", "数量"}},
    {"Favorites", {nullptr, "Favoris", "Favoriten", "Favoritos", "Preferiti", "Ulubione", "Избранное", "お気に入り", "즐겨찾기", "收藏"}},
    {"Favorite", {nullptr, "Favori", "Favorit", "Favorito", "Preferito", "Ulubione", "В избранное", "お気に入り", "즐겨찾기", "收藏"}},
    {"Recent", {nullptr, "Récents", "Zuletzt", "Recientes", "Recenti", "Ostatnie", "Недавние", "最近", "최근", "最近"}},
    {"Text", {nullptr, "Texte", "Text", "Texto", "Testo", "Tekst", "Текст", "テキスト", "텍스트", "文本"}},
    {"Enter types in it.", {nullptr, "Entrée pour écrire.", "Enter zum Schreiben.", "Intro para escribir.", "Invio per scrivere.", "Enter, aby pisać.", "Enter — ввести текст.", "Enterで入力します。", "Enter로 입력합니다.", "按 Enter 输入。"}},
    {"Type the text. Enter keeps it, Esc gives up, Backspace erases.", {nullptr, "Tapez le texte. Entrée le garde, Échap abandonne, Retour arrière efface.", "Text eingeben. Enter übernimmt, Esc bricht ab, Rücktaste löscht.", "Escriba el texto. Intro lo guarda, Esc cancela, Retroceso borra.", "Scrivi il testo. Invio lo conferma, Esc annulla, Backspace cancella.", "Wpisz tekst. Enter zatwierdza, Esc anuluje, Backspace usuwa.", "Введите текст. Enter — сохранить, Esc — отмена, Backspace — стереть.", "テキストを入力。Enterで確定、Escで取り消し、BackSpaceで削除。", "텍스트를 입력하세요. Enter는 저장, Esc는 취소, Backspace는 지우기.", "输入文本。Enter 确认，Esc 放弃，退格删除。"}},
    {"Enter: your own number, from {} to {}", {nullptr, "Entrée : votre propre nombre, de {} à {}", "Eingabe: eine eigene Zahl, von {} bis {}", "Intro: tu propio número, de {} a {}", "Invio: un numero a scelta, da {} a {}", "Enter: własna liczba, od {} do {}", "Enter: своё число, от {} до {}", "Enter: 好きな数値を入力（{}～{}）", "Enter: 원하는 수 입력({}~{})", "Enter：输入自定义数值，{} 到 {}"}},
    {"Type a number from {} to {}. Enter keeps it, Esc gives up, Backspace erases.", {nullptr, "Tapez un nombre de {} à {}. Entrée le garde, Échap abandonne, Retour arrière efface.", "Eine Zahl von {} bis {} eingeben. Enter übernimmt, Esc bricht ab, Rücktaste löscht.", "Escriba un número de {} a {}. Intro lo guarda, Esc cancela, Retroceso borra.", "Scrivi un numero da {} a {}. Invio lo conferma, Esc annulla, Backspace cancella.", "Wpisz liczbę od {} do {}. Enter zatwierdza, Esc anuluje, Backspace usuwa.", "Введите число от {} до {}. Enter — сохранить, Esc — отмена, Backspace — стереть.", "{}～{} の数値を入力。Enterで確定、Escで取り消し、BackSpaceで削除。", "{}~{} 사이의 수를 입력하세요. Enter는 저장, Esc는 취소, Backspace는 지우기.", "输入 {} 到 {} 之间的数字。Enter 确认，Esc 放弃，退格删除。"}},
    {"Name", {nullptr, "Nom", "Name", "Nombre", "Nome", "Nazwa", "Название", "名前", "이름", "名称"}},
    {"Go there", {nullptr, "Y aller", "Dorthin gehen", "Ir allí", "Vai lì", "Przejdź tam", "Перейти сюда", "ここへ移動", "이곳으로 이동", "前往此处"}},
    {"Forget this position", {nullptr, "Oublier cette position", "Diese Position vergessen", "Olvidar esta posición", "Dimentica questa posizione", "Zapomnij tę pozycję", "Забыть эту позицию", "この位置を消去", "이 위치 지우기", "清除此位置"}},
    {"This position was forgotten.", {nullptr, "Cette position a été oubliée.", "Diese Position wurde vergessen.", "Esta posición se olvidó.", "Questa posizione è stata dimenticata.", "Ta pozycja została zapomniana.", "Эта позиция забыта.", "この位置は消去されました。", "이 위치는 지워졌습니다.", "此位置已清除。"}},
    {"Forgotten: {}", {nullptr, "Oubliée : {}", "Vergessen: {}", "Olvidada: {}", "Dimenticata: {}", "Zapomniano: {}", "Забыто: {}", "消去: {}", "지움: {}", "已清除：{}"}},
    {"Free camera", {nullptr, "Caméra libre", "Freie Kamera", "Cámara libre", "Telecamera libera", "Wolna kamera", "Свободная камера", "フリーカメラ", "자유 카메라", "自由镜头"}},
    {"The view leaves the character: the mouse turns it as the game's camera, the game's movement keys move it along the view (jump up, crouch down, sprint faster).",
     {nullptr, "La vue quitte le personnage : la souris la tourne comme la caméra du jeu, les touches de déplacement du jeu la font avancer dans le sens de la vue (saut pour monter, accroupi pour descendre, course pour aller plus vite).",
      "Die Ansicht verlässt die Figur: Die Maus dreht sie wie die Kamera des Spiels, die Bewegungstasten des Spiels bewegen sie in Blickrichtung (Springen nach oben, Ducken nach unten, Sprinten schneller).",
      "La vista deja al personaje: el ratón la gira como la cámara del juego, las teclas de movimiento del juego la mueven en la dirección de la vista (saltar para subir, agacharse para bajar, correr para ir más rápido).",
      "La visuale lascia il personaggio: il mouse la ruota come la telecamera del gioco, i tasti di movimento del gioco la spostano nella direzione della vista (salto per salire, accovacciarsi per scendere, corsa per andare più veloce).",
      "Widok opuszcza postać: mysz obraca go jak kamerę gry, klawisze ruchu gry przesuwają go w kierunku widoku (skok w górę, kucanie w dół, bieg szybciej).",
      "Вид отделяется от персонажа: мышь поворачивает его, как камеру игры, клавиши движения игры двигают его по направлению взгляда (прыжок вверх, присед вниз, бег быстрее).",
      "視点がキャラクターから離れる。マウスでゲームのカメラのように回し、ゲームの移動キーで視線の方向へ動かす（ジャンプで上昇、しゃがみで下降、ダッシュで加速）。",
      "시점이 캐릭터를 떠납니다. 마우스로 게임 카메라처럼 돌리고, 게임의 이동 키로 시선 방향으로 움직입니다(점프로 위로, 웅크리기로 아래로, 달리기로 더 빠르게).",
      "视角离开角色：鼠标像游戏镜头一样转动它，游戏的移动键让它沿视线方向移动（跳跃上升，蹲下下降，奔跑加速）。"}},
    {"The view leaves the character, the game gets no keys: mouse or arrows turn, the game's movement keys move (jump up, sprint faster).",
     {nullptr,
      "La vue quitte le personnage, le jeu ne reçoit plus les touches : souris ou flèches pour tourner, les touches de déplacement du jeu pour avancer (saut pour monter, sprint pour aller plus vite).",
      "Die Ansicht verlässt die Figur, das Spiel erhält keine Tasten: Maus oder Pfeile drehen, die Bewegungstasten des Spiels bewegen (Springen hoch, Sprinten schneller).",
      "La vista deja al personaje y el juego no recibe teclas: ratón o flechas para girar, las teclas de movimiento del juego para moverse (saltar para subir, esprintar para ir más rápido).",
      "La visuale lascia il personaggio e il gioco non riceve tasti: mouse o frecce per girare, i tasti di movimento del gioco per muoversi (salto per salire, scatto per andare più veloce).",
      "Widok opuszcza postać, gra nie dostaje klawiszy: mysz lub strzałki obracają, klawisze ruchu gry przesuwają (skok w górę, sprint szybciej).",
      "Камера отделяется от персонажа, игра не получает клавиши: мышь или стрелки поворачивают, клавиши передвижения игры двигают (прыжок вверх, бег быстрее).",
      "視点がキャラクターから離れ、ゲームはキー入力を受け取りません。マウスか矢印キーで回転、ゲームの移動キーで移動（ジャンプで上昇、ダッシュで高速）。",
      "시점이 캐릭터에서 벗어나고 게임은 키를 받지 않습니다. 마우스나 화살표로 회전, 게임의 이동 키로 이동(점프로 위로, 질주로 더 빠르게).",
      "视角离开角色，游戏不再接收按键：鼠标或方向键转向，游戏的移动键移动（跳跃上升，冲刺更快）。"}},
    {"Free camera turned off: the game took its view back", {nullptr, "Caméra libre désactivée : le jeu a repris sa vue", "Freie Kamera aus: das Spiel hat seine Ansicht zurückgenommen", "Cámara libre desactivada: el juego recuperó su vista", "Telecamera libera disattivata: il gioco ha ripreso la sua visuale", "Wolna kamera wyłączona: gra przejęła widok", "Свободная камера выключена: игра вернула свой вид", "フリーカメラ解除：ゲームが視点を戻しました", "자유 카메라 꺼짐: 게임이 시점을 되돌렸습니다", "自由镜头已关闭：游戏收回了视角"}},
    {"The view leaves the character, the game gets no keys: mouse or arrows turn, the game's movement keys move (jump up, crouch down, sprint faster), Page Up and Down zoom.",
     {nullptr,
      "La vue quitte le personnage, le jeu ne reçoit plus les touches : souris ou flèches pour tourner, les touches de déplacement du jeu pour avancer (saut pour monter, accroupi pour descendre, sprint pour aller plus vite), Page haut et Page bas pour zoomer.",
      "Die Ansicht verlässt die Figur, das Spiel erhält keine Tasten: Maus oder Pfeile drehen, die Bewegungstasten des Spiels bewegen (Springen hoch, Ducken runter, Sprinten schneller), Bild auf und Bild ab zoomen.",
      "La vista deja al personaje, el juego no recibe teclas: ratón o flechas para girar, las teclas de movimiento del juego para moverse (saltar sube, agacharse baja, esprintar más rápido), Re Pág y Av Pág para el zoom.",
      "La visuale lascia il personaggio, il gioco non riceve tasti: mouse o frecce per girare, i tasti di movimento del gioco per muoversi (salto su, accovacciarsi giù, scatto più veloce), Pag su e Pag giù per lo zoom.",
      "Widok opuszcza postać, gra nie dostaje klawiszy: mysz lub strzałki obracają, klawisze ruchu z gry poruszają (skok w górę, kucanie w dół, sprint szybciej), Page Up i Page Down przybliżają.",
      "Камера покидает персонажа, игра не получает клавиш: мышь или стрелки поворачивают, клавиши движения игры перемещают (прыжок вверх, присед вниз, бег быстрее), Page Up и Page Down приближают.",
      "視点がキャラクターから離れ、ゲームにキーは届きません：マウスか矢印キーで回転、ゲームの移動キーで移動（ジャンプで上昇、しゃがみで下降、ダッシュで加速）、Page Up と Page Down でズーム。",
      "시점이 캐릭터를 떠나고 게임은 키를 받지 않습니다: 마우스나 화살표로 회전, 게임의 이동 키로 이동(점프 상승, 웅크리기 하강, 질주 가속), Page Up과 Page Down으로 확대.",
      "视角离开角色，游戏不再接收按键：鼠标或方向键转向，游戏的移动键移动（跳跃上升，蹲下下降，冲刺加速），Page Up 和 Page Down 缩放。"}},
    {"Pause while the menu is open", {nullptr, "Pause quand le menu est ouvert", "Pause bei geöffnetem Menü", "Pausa con el menú abierto", "Pausa a menu aperto", "Pauza przy otwartym menu", "Пауза при открытом меню", "メニューを開いている間は一時停止", "메뉴가 열려 있는 동안 일시정지", "菜单打开时暂停"}},
    {"Open this menu and the game stops, fights too; close it and it goes on.", {nullptr, "Ouvrez ce menu et le jeu s'arrête, les combats aussi ; fermez-le et il reprend.", "Öffnen Sie dieses Menü, hält das Spiel an, auch Kämpfe; schließen Sie es, geht es weiter.", "Abre este menú y el juego se detiene, también los combates; ciérralo y continúa.", "Apri questo menu e il gioco si ferma, combattimenti compresi; chiudilo e riprende.", "Otwórz to menu, a gra się zatrzyma, walki też; zamknij je, a ruszy dalej.", "Откройте это меню, и игра остановится, бои тоже; закройте, и она продолжится.", "このメニューを開くと戦闘中でもゲームが止まり、閉じると再開します。", "이 메뉴를 열면 전투 중에도 게임이 멈추고, 닫으면 다시 진행됩니다.", "打开此菜单，游戏即停止，战斗也会停止；关闭后继续。"}},
    {"Freeze the world", {nullptr, "Figer le monde", "Welt einfrieren", "Congelar el mundo", "Congela il mondo", "Zatrzymaj świat", "Заморозить мир", "世界を止める", "세계 정지", "冻结世界"}},
    {"Time almost stops; the free camera still moves. For photos.", {nullptr, "Le temps s'arrête presque ; la caméra libre bouge toujours. Pour les photos.", "Die Zeit steht fast still; die freie Kamera bewegt sich weiter. Für Fotos.", "El tiempo casi se detiene; la cámara libre sigue moviéndose. Para fotos.", "Il tempo quasi si ferma; la telecamera libera si muove ancora. Per le foto.", "Czas niemal staje; wolna kamera nadal się porusza. Do zdjęć.", "Время почти останавливается; свободная камера продолжает двигаться. Для снимков.", "時間がほぼ止まり、フリーカメラは動かせます。写真用。", "시간이 거의 멈추고 자유 카메라는 계속 움직입니다. 사진용.", "时间几乎停止，自由镜头仍可移动。用于拍照。"}},
    {"Hide the interface", {nullptr, "Masquer l'interface", "Oberfläche ausblenden", "Ocultar la interfaz", "Nascondi l'interfaccia", "Ukryj interfejs", "Скрыть интерфейс", "UIを隠す", "인터페이스 숨기기", "隐藏界面"}},
    {"The game's own interface, given back as it was when switched off.", {nullptr, "L'interface du jeu, rendue telle quelle à la désactivation.", "Die Oberfläche des Spiels, beim Ausschalten wie zuvor zurückgegeben.", "La interfaz del juego, devuelta tal cual al desactivarlo.", "L'interfaccia del gioco, restituita com'era allo spegnimento.", "Interfejs gry, przywracany bez zmian po wyłączeniu.", "Интерфейс игры; при выключении возвращается как был.", "ゲームのUI。オフにすると元に戻ります。", "게임 인터페이스이며, 끄면 원래대로 돌아옵니다.", "游戏自身的界面，关闭时恢复原样。"}},
    {"Remove black bars", {nullptr, "Retirer les bandes noires", "Schwarze Balken entfernen", "Quitar las franjas negras", "Rimuovi le bande nere", "Usuń czarne pasy", "Убрать чёрные полосы", "黒帯を消す", "검은 띠 제거", "去除黑边"}},
    {"For a wide screen: the picture fills it, in game and in cutscenes; the view widens instead of being cut.", {nullptr, "Pour un écran large : l'image le remplit, en jeu et dans les cinématiques ; la vue s'élargit au lieu d'être coupée.", "Für breite Bildschirme: Das Bild füllt ihn, im Spiel und in Zwischensequenzen; die Sicht wird breiter statt beschnitten.", "Para pantallas anchas: la imagen la llena, en el juego y en las cinemáticas; la vista se ensancha en lugar de recortarse.", "Per schermi larghi: l'immagine lo riempie, in gioco e nei filmati; la visuale si allarga invece di essere tagliata.", "Dla szerokich ekranów: obraz wypełnia ekran, w grze i w przerywnikach; widok się poszerza zamiast być przycinany.", "Для широких экранов: изображение заполняет экран в игре и в роликах; обзор расширяется, а не обрезается.", "ワイド画面向け：ゲーム中もムービーも画面いっぱいに表示し、切り取らずに視野を広げます。", "와이드 화면용: 게임과 컷신 모두 화면을 가득 채우며, 잘리는 대신 시야가 넓어집니다.", "适用于宽屏：游戏和过场动画都铺满屏幕，视野变宽而非被裁切。"}},
    {"Field of view", {nullptr, "Champ de vision", "Sichtfeld", "Campo de visión", "Campo visivo", "Pole widzenia", "Поле зрения", "視野角", "시야각", "视野"}},
    {"Degrees added to the game's own view; its zooms (aiming, sprinting) are kept.", {nullptr, "Degrés ajoutés à la vue du jeu ; ses zooms (visée, sprint) sont conservés.", "Grad, die zur Sicht des Spiels hinzukommen; seine Zooms (Zielen, Sprinten) bleiben erhalten.", "Grados añadidos a la vista del juego; sus zooms (apuntar, esprintar) se conservan.", "Gradi aggiunti alla visuale del gioco; i suoi zoom (mira, scatto) restano.", "Stopnie dodane do widoku gry; jej przybliżenia (celowanie, sprint) zostają.", "Градусы, добавляемые к обзору игры; её приближения (прицеливание, бег) сохраняются.", "ゲーム本来の視野に加える角度。照準やダッシュのズームはそのまま。", "게임 시야에 더해지는 각도이며, 조준·질주 시 줌은 유지됩니다.", "在游戏原有视野上增加的度数；瞄准、冲刺时的缩放保留。"}},
    {"Not available in this game", {nullptr, "Indisponible dans ce jeu", "In diesem Spiel nicht verfügbar", "No disponible en este juego", "Non disponibile in questo gioco", "Niedostępne w tej grze", "Недоступно в этой игре", "このゲームでは使えません", "이 게임에서는 사용할 수 없습니다", "此游戏不可用"}},
    {"Free camera not available in this game", {nullptr, "Caméra libre indisponible dans ce jeu", "Freie Kamera in diesem Spiel nicht verfügbar", "Cámara libre no disponible en este juego", "Telecamera libera non disponibile in questo gioco", "Wolna kamera niedostępna w tej grze", "Свободная камера недоступна в этой игре", "このゲームではフリーカメラを使えません", "이 게임에서는 자유 카메라를 사용할 수 없습니다", "此游戏不支持自由镜头"}},
    {"Level", {nullptr, "Niveau", "Stufe", "Nivel", "Livello", "Poziom", "Уровень", "レベル", "레벨", "等级"}},
    {"Gain a level", {nullptr, "Gagner un niveau", "Eine Stufe aufsteigen", "Subir un nivel", "Sali di livello", "Zdobądź poziom", "Получить уровень", "レベルを上げる", "레벨 올리기", "提升一级"}},
    {"Done once, now.", {nullptr, "Fait une fois, maintenant.", "Einmal ausgeführt, jetzt.", "Se hace una vez, ahora.", "Fatto una volta, ora.", "Wykonane raz, teraz.", "Выполняется один раз, сейчас.", "今、一度だけ行います。", "지금 한 번 수행합니다.", "立即执行一次。"}},
    {"Kept at its most while on, after each load too.", {nullptr, "Maintenu à son maximum tant que c’est activé, après chaque chargement aussi.", "Bleibt auf dem Höchstwert, solange aktiv, auch nach jedem Laden.", "Se mantiene al máximo mientras esté activo, también tras cada carga.", "Mantenuto al massimo finché è attivo, anche dopo ogni caricamento.", "Utrzymywane na maksimum, dopóki włączone, także po każdym wczytaniu.", "Держится на максимуме, пока включено, и после каждой загрузки.", "オンの間は最大値に保たれ、ロードのたびにも維持されます。", "켜져 있는 동안 최대치로 유지되며, 불러올 때마다 유지됩니다.", "开启期间保持在最大值，每次读档后也保持。"}},
    {"Comes where you look, hostile. Kill nearby enemies takes it away.", {nullptr, "Apparaît là où vous regardez, hostile. « Tuer les ennemis proches » le fait disparaître.", "Erscheint, wohin du schaust, feindselig. „Gegner in der Nähe töten“ entfernt es.", "Aparece donde miras, hostil. «Matar a los enemigos cercanos» lo elimina.", "Appare dove guardi, ostile. «Uccidi i nemici vicini» lo elimina.", "Pojawia się tam, gdzie patrzysz, wrogi. „Zabij pobliskich wrogów” go usuwa.", "Появляется там, куда вы смотрите, враждебным. «Убить ближайших врагов» убирает его.", "見ている場所に敵対状態で現れます。「近くの敵を倒す」で消せます。", "바라보는 곳에 적대적으로 나타납니다. '근처의 적 처치'로 없앨 수 있습니다.", "出现在你注视的地方，敌对。“杀死附近的敌人”可将其清除。"}},
    {"The view leaves the character, the game gets no keys: mouse or arrows turn, your movement keys move (jump up, crouch down, sprint faster). A load takes the view back.", {nullptr, "La vue quitte le personnage, le jeu ne reçoit plus les touches : la souris ou les flèches tournent, vos touches de déplacement déplacent (saut pour monter, s'accroupir pour descendre, sprint pour accélérer). Un chargement reprend la vue.", "Die Ansicht verlässt die Figur, das Spiel erhält keine Tasten: Maus oder Pfeile drehen, deine Bewegungstasten bewegen (Springen hoch, Ducken runter, Sprinten schneller). Ein Ladevorgang nimmt die Ansicht zurück.", "La vista deja al personaje y el juego no recibe teclas: el ratón o las flechas giran, tus teclas de movimiento mueven (saltar sube, agacharse baja, esprintar acelera). Una carga recupera la vista.", "La visuale lascia il personaggio, il gioco non riceve tasti: mouse o frecce ruotano, i tuoi tasti di movimento muovono (salto sale, accovacciarsi scende, scatto più veloce). Un caricamento riprende la visuale.", "Widok opuszcza postać, gra nie dostaje klawiszy: mysz lub strzałki obracają, twoje klawisze ruchu przesuwają (skok w górę, kucanie w dół, sprint szybciej). Wczytanie przywraca widok.", "Камера покидает персонажа, игра не получает клавиш: мышь или стрелки поворачивают, ваши клавиши движения перемещают (прыжок вверх, присед вниз, бег быстрее). Загрузка возвращает вид.", "視点がキャラクターから離れ、ゲームはキー入力を受けません。マウスか矢印キーで回転、移動キーで移動（ジャンプで上昇、しゃがみで下降、ダッシュで加速）。ロードすると視点が戻ります。", "시점이 캐릭터를 떠나고 게임은 키 입력을 받지 않습니다. 마우스나 방향키로 회전, 이동 키로 이동(점프로 위로, 웅크리기로 아래로, 질주로 빠르게). 불러오기를 하면 시점이 돌아옵니다.", "视角离开角色，游戏不再接收按键：鼠标或方向键转向，你的移动键移动（跳跃上升、蹲下下降、冲刺加速）。读档会收回视角。"}},
    {"Kept while on, after each load too.", {nullptr, "Maintenu tant que c’est activé, après chaque chargement aussi.", "Bleibt erhalten, solange aktiv, auch nach jedem Laden.", "Se mantiene mientras esté activo, también tras cada carga.", "Mantenuto finché è attivo, anche dopo ogni caricamento.", "Utrzymywane, dopóki włączone, także po każdym wczytaniu.", "Сохраняется, пока включено, и после каждой загрузки.", "オンの間は保持され、ロードのたびにも維持されます。", "켜져 있는 동안 유지되며, 불러올 때마다 유지됩니다.", "开启期间保持，每次读档后也保持。"}},
    {"Kept while on, after each load too; the game's own given back when off.", {nullptr, "Maintenu tant que c’est activé, après chaque chargement aussi ; la valeur du jeu est rendue à l’arrêt.", "Bleibt erhalten, solange aktiv, auch nach jedem Laden; beim Ausschalten erhält das Spiel seinen Wert zurück.", "Se mantiene mientras esté activo, también tras cada carga; al desactivarlo, el juego recupera su valor.", "Mantenuto finché è attivo, anche dopo ogni caricamento; quando si disattiva, il gioco riprende il suo valore.", "Utrzymywane, dopóki włączone, także po każdym wczytaniu; po wyłączeniu gra odzyskuje swoją wartość.", "Сохраняется, пока включено, и после каждой загрузки; при выключении игре возвращается её значение.", "オンの間は保持され、ロードのたびにも維持されます。オフにするとゲーム本来の値に戻ります。", "켜져 있는 동안 유지되며, 불러올 때마다 유지됩니다. 끄면 게임 원래 값으로 돌아갑니다.", "开启期间保持，每次读档后也保持；关闭时恢复游戏原本的值。"}},
    {"Done through the game's own functions.", {nullptr, "Fait par les fonctions du jeu lui-même.", "Über die eigenen Funktionen des Spiels.", "Hecho con las propias funciones del juego.", "Fatto tramite le funzioni del gioco stesso.", "Wykonane własnymi funkcjami gry.", "Через собственные функции игры.", "ゲーム自身の機能で行います。", "게임 자체의 기능으로 수행합니다.", "通过游戏自身的功能完成。"}},
    {"Enter, then Enter again, adds this amount; another one typed is kept.", {nullptr, "Entrée, puis Entrée à nouveau, ajoute ce montant ; un autre montant saisi est conservé.", "Enter, dann noch einmal Enter, fügt diese Menge hinzu; eine andere eingegebene wird behalten.", "Intro y luego Intro otra vez añade esta cantidad; otra cantidad escrita se conserva.", "Invio, poi di nuovo Invio, aggiunge questa quantità; un'altra digitata viene mantenuta.", "Enter, a potem ponownie Enter, dodaje tę ilość; wpisana inna zostaje zapamiętana.", "Enter, затем снова Enter добавляет это количество; другое введённое сохраняется.", "Enter を押してもう一度 Enter でこの量を追加します。入力した別の量は保持されます。", "Enter를 누른 뒤 다시 Enter를 누르면 이만큼 추가됩니다. 입력한 다른 값은 유지됩니다.", "按 Enter 后再按一次 Enter 即添加此数量；输入的其他数量会被保留。"}},
    {"Could not do it: {}", {nullptr, "Impossible : {}", "Nicht möglich: {}", "No se pudo: {}", "Impossibile: {}", "Nie udało się: {}", "Не удалось: {}", "できませんでした: {}", "할 수 없음: {}", "无法完成：{}"}},
    {"Value", {nullptr, "Valeur", "Wert", "Valor", "Valore", "Wartość", "Значение", "値", "값", "数值"}},
    {"Read from the game.", {nullptr, "Lue dans le jeu.", "Aus dem Spiel gelesen.", "Leído del juego.", "Letto dal gioco.", "Odczytane z gry.", "Читается из игры.", "ゲームから読み取ります。", "게임에서 읽어 옵니다.", "从游戏中读取。"}},
    {"This game was updated since its menu was made: some of it may no longer work", {nullptr, "Ce jeu a été mis à jour depuis la création de son menu : une partie peut ne plus fonctionner", "Dieses Spiel wurde seit der Erstellung seines Menüs aktualisiert: manches funktioniert vielleicht nicht mehr", "Este juego se actualizó después de crear su menú: parte de él puede no funcionar", "Questo gioco è stato aggiornato dopo la creazione del suo menu: qualcosa potrebbe non funzionare più", "Ta gra została zaktualizowana od czasu utworzenia jej menu: część może już nie działać", "Игра обновилась после создания её меню: что-то может больше не работать", "メニュー作成後にゲームが更新されました：一部が動作しない可能性があります", "메뉴를 만든 뒤 게임이 업데이트되었습니다: 일부가 작동하지 않을 수 있습니다", "此游戏在其菜单制作后已更新：部分功能可能不再有效"}},
    {"This game was updated since its menu was made: what no longer works is greyed out",
     {nullptr, "Ce jeu a été mis à jour depuis la création de son menu : ce qui ne marche plus est grisé",
      "Dieses Spiel wurde seit der Erstellung seines Menüs aktualisiert: Was nicht mehr funktioniert, ist ausgegraut",
      "Este juego se actualizó desde que se creó su menú: lo que ya no funciona aparece en gris",
      "Questo gioco è stato aggiornato dopo la creazione del suo menu: ciò che non funziona più è in grigio",
      "Ta gra została zaktualizowana od utworzenia jej menu: to, co już nie działa, jest wyszarzone",
      "Игра обновилась после создания её меню: то, что больше не работает, отключено",
      "メニュー作成後にこのゲームが更新されました。動作しなくなった機能はグレー表示されます",
      "메뉴를 만든 뒤 게임이 업데이트되었습니다. 더 이상 작동하지 않는 기능은 회색으로 표시됩니다",
      "此游戏在其菜单制作后已更新：不再可用的功能显示为灰色"}},
    {"In combat", {nullptr, "En combat", "Im Kampf", "En combate", "In combattimento", "W walce", "В бою", "戦闘中", "전투 중", "战斗中"}},
    {"Yes", {nullptr, "Oui", "Ja", "Sí", "Sì", "Tak", "Да", "はい", "예", "是"}},
    {"No", {nullptr, "Non", "Nein", "No", "No", "Nie", "Нет", "いいえ", "아니요", "否"}},
    {"World", {nullptr, "Monde", "Welt", "Mundo", "Mondo", "Świat", "Мир", "ワールド", "월드", "世界"}},
    {"Gold", {nullptr, "Or", "Gold", "Oro", "Oro", "Złoto", "Золото", "ゴールド", "골드", "金币"}},
    // ---- Item categories as games name them
    {"Armor", {nullptr, "Armures", "Rüstungen", "Armaduras", "Armature", "Pancerze", "Броня", "防具", "방어구", "护甲"}},
    {"Consumables", {nullptr, "Consommables", "Verbrauchsgüter", "Consumibles", "Consumabili", "Przedmioty użytkowe", "Расходники", "消耗品", "소모품", "消耗品"}},
    {"Consumable", {nullptr, "Consommables", "Verbrauchsgüter", "Consumibles", "Consumabili", "Przedmioty użytkowe", "Расходники", "消耗品", "소모품", "消耗品"}},
    {"Crafting ingredients", {nullptr, "Ingrédients d'artisanat", "Handwerkszutaten", "Ingredientes de fabricación", "Ingredienti di creazione", "Składniki rzemieślnicze", "Материалы для крафта", "クラフト素材", "제작 재료", "制作材料"}},
    {"Potion", {nullptr, "Potions", "Tränke", "Pociones", "Pozioni", "Mikstury", "Зелья", "ポーション", "물약", "药水"}},
    {"Key", {nullptr, "Clés", "Schlüssel", "Llaves", "Chiavi", "Klucze", "Ключи", "鍵", "열쇠", "钥匙"}},
};
// clang-format on

std::atomic<std::size_t> g_language{0};
std::atomic<const char* (*)()> g_source{nullptr};

const std::unordered_map<std::string_view, const Entry*>& table()
{
    static const auto map = [] {
        std::unordered_map<std::string_view, const Entry*> built;
        for (const Entry& entry : kTable)
            built.emplace(entry.key, &entry);
        return built;
    }();
    return map;
}

std::size_t indexOf(std::string_view code)
{
    for (std::size_t i = 0; i < std::size(kLanguages); ++i) {
        const std::string_view known = kLanguages[i].code;
        if (code.starts_with(known) && (code.size() == known.size() || code[known.size()] == '-' || code[known.size()] == '_'))
            return i;
    }
    return 0;
}

std::size_t current()
{
    if (const auto source = g_source.load())
        return indexOf(source());
    return g_language;
}

// The games' texts (addTranslations): by English text, each language's (empty: none). Never changed once added, so the
// pointers tr() gives stay good; a node map keeps them in place.
// A game's texts: by English text, each language's translation (empty: none).
using Translations = std::map<std::string, std::array<std::string, std::size(kLanguages)>, std::less<>>;
Translations g_added;
std::shared_mutex g_addedLock;
std::atomic<bool> g_anyAdded = false; // none yet: tr() takes no lock (a game without its own texts)

// Whether every brace of a text is in a "{}" pair, the only form trf() fills: another ("{0}", a lone "}") would throw.
bool bracesPaired(std::string_view text)
{
    for (std::size_t i = 0; i < text.size(); ++i)
        if (text[i] == '{' && (i + 1 >= text.size() || text[++i] != '}'))
            return false;
        else if (text[i] == '}' && (i == 0 || text[i - 1] != '{'))
            return false;
    return true;
}

std::size_t placesOf(std::string_view text)
{
    std::size_t count = 0;
    for (std::size_t at = text.find("{}"); at != std::string_view::npos; at = text.find("{}", at + 2))
        ++count;
    return count;
}

} // namespace

std::string checkTranslations()
{
    for (const Entry& entry : kTable)
        for (std::size_t i = 0; i < entry.text.size(); ++i)
            if (entry.text[i] && placesOf(entry.text[i]) != placesOf(entry.key))
                return std::format("{} in {}: {}", entry.key, kLanguages[i].code, entry.text[i]);
    return {};
}

std::span<const Language> languages()
{
    return kLanguages;
}

void setLanguage(std::string_view code)
{
    g_language = indexOf(code);
}

const char* language()
{
    return kLanguages[current()].code;
}

void setLanguageSource(const char* (*source)())
{
    g_source = source;
}

const char* tr(const char* english)
{
    if (!english)
        return "";
    const auto found = table().find(english);
    if (found == table().end()) {
        if (!g_anyAdded.load(std::memory_order_acquire))
            return english;
        const std::shared_lock guard(g_addedLock);
        const auto added = g_added.find(std::string_view(english));
        if (added == g_added.end() || added->second[current()].empty())
            return english;
        return added->second[current()].c_str();
    }
    const char* text = found->second->text[current()];
    return text ? text : found->second->text[0] ? found->second->text[0] : english;
}

namespace {

// A line of a translations file without what ends it (a carriage return, spaces, tabs).
std::string_view trimmed(std::string_view line)
{
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
        line.remove_suffix(1);
    return line;
}

// A text of a translations file, its "\n" made a line break.
std::string unescaped(std::string_view line)
{
    std::string out;
    for (std::size_t i = 0; i < line.size(); ++i)
        if (line[i] == '\\' && i + 1 < line.size() && line[i + 1] == 'n')
            out += '\n', ++i;
        else
            out += line[i];
    return out;
}

// A translations file read; what was refused in `problems`.
Translations parseTranslations(std::string_view text, std::string* problems)
{
    Translations read;
    std::string english;
    std::size_t number = 0;
    const auto refuse = [&](const std::string& why) {
        if (problems)
            *problems += std::format("{}line {}: {}", problems->empty() ? "" : "; ", number, why);
    };
    if (text.starts_with("\xEF\xBB\xBF")) // a byte order mark (Notepad, PowerShell 5): not part of the first text
        text.remove_prefix(3);
    for (std::size_t at = 0; at <= text.size();) {
        const std::size_t end = std::min(text.find('\n', at), text.size());
        const std::string_view line = trimmed(text.substr(at, end - at));
        at = end + 1;
        ++number;
        const std::size_t indent = line.find_first_not_of(" \t");
        if (indent == std::string_view::npos || line[indent] == '#')
            continue;
        if (indent == 0) { // an English text
            english = unescaped(line);
            if (!bracesPaired(english)) {
                refuse(english + ": a brace outside a {} pair");
                english.clear();
            }
            continue;
        }
        const std::string_view rest = line.substr(indent);
        const std::size_t space = rest.find(' ');
        const std::string_view code = rest.substr(0, space);
        const auto language = std::ranges::find(kLanguages, code, &Language::code);
        if (english.empty() || space == std::string_view::npos || language == std::end(kLanguages)) {
            refuse(english.empty() ? "a translation before any English text" : "expected a language code and its text");
            continue;
        }
        std::string translated = unescaped(rest.substr(space + 1));
        if (!bracesPaired(translated)) {
            refuse(std::format("{} in {}: a brace outside a {{}} pair", english, code));
            continue;
        }
        if (placesOf(translated) != placesOf(english)) {
            refuse(std::format("{} in {}: its {{}} places differ", english, code));
            continue;
        }
        read[english][static_cast<std::size_t>(language - std::begin(kLanguages))] = std::move(translated);
    }
    return read;
}

} // namespace

std::size_t addTranslations(std::string_view text, std::string* problems)
{
    Translations read = parseTranslations(text, problems);
    // Counted: the texts the player can see translated, which the menu does not translate itself.
    std::size_t added = 0;
    {
        const std::unique_lock guard(g_addedLock);
        for (auto& [key, texts] : read) {
            const bool shows = !table().contains(key) && std::ranges::any_of(texts, [](const std::string& t) { return !t.empty(); });
            added += g_added.emplace(key, std::move(texts)).second && shows; // a text added twice keeps its first translations
        }
        g_anyAdded.store(!g_added.empty(), std::memory_order_release);
    }
    return added;
}

std::string shown(const std::string& text)
{
    std::size_t at = text.find(kLaterSeparator);
    if (at == std::string::npos)
        return tr(text.c_str());
    const std::string pattern = tr(text.substr(0, at).c_str());
    std::string out;
    std::size_t from = 0;
    // Each {} of the translated template takes the next value, itself translated; a missing value leaves {} empty.
    for (std::size_t place; (place = pattern.find("{}", from)) != std::string::npos; from = place + 2) {
        out += pattern.substr(from, place - from);
        if (at != std::string::npos) {
            const std::size_t end = text.find(kLaterSeparator, at + 1);
            out += tr(text.substr(at + 1, end == std::string::npos ? std::string::npos : end - at - 1).c_str());
            at = end;
        }
    }
    return out + pattern.substr(from);
}

} // namespace xm
