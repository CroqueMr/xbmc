// SPDX-License-Identifier: GPL-2.0-or-later
'use strict';

const paths = {
  down: 'M6 9l6 6 6-6',
  refresh: 'M20 5v6h-6M20 11a8 8 0 1 0-1.6 6',
  up: 'M6 15l6-6 6 6',
  left: 'M15 6l-6 6 6 6',
  right: 'M9 6l6 6-6 6',
  chev: 'M7 10l5 5 5-5',
  back: 'M9 5l-6 6 6 6M3 11h11a6.5 6.5 0 0 1 6.5 6.5V19',
  home: 'M3 10.3 10.8 3.5q1.2-1 2.4 0l7.8 6.8V19a2 2 0 0 1-2 2h-4.5v-6a1 1 0 0 0-1-1h-3a1 1 0 0 0-1 1v6H5a2 2 0 0 1-2-2Z',
  more: 'M5 12h.1M12 12h.1M19 12h.1',
  close: 'M6 6l12 12M6 18L18 6',
  pause: 'M5 5h4v14H5zM15 5h4v14h-4z',
  play: 'M6 4l14 8-14 8Z',
  stop: 'M7 5h10q2 0 2 2v10q0 2-2 2H7q-2 0-2-2V7q0-2 2-2Z',
  prev: 'M5 5v14M19 5L8 12l11 7z',
  next: 'M19 5v14M5 5l11 7-11 7z',
  less: 'M5 12h14',
  add: 'M5 12h14M12 5v14',
  volume: 'M3 9h4l5-4v14l-5-4H3zM16 9q3 3 0 6M19 6q6 6 0 12',
  mute: 'M3 9h4l5-4v14l-5-4H3zM16 10l5 5M21 10l-5 5',
  screen: 'M4.5 4h15Q22 4 22 6.5V15q0 2.5-2.5 2.5h-15Q2 17.5 2 15V6.5Q2 4 4.5 4ZM8 21h8',
  input: 'M10 4h11v16H10M2 12h13M10 7l5 5-5 5',
  remote: 'M8 2h8q2 0 2 2v16q0 2-2 2H8q-2 0-2-2V4q0-2 2-2M12 6a2.5 2.5 0 1 0 .01 0M10 15h.2M14 15h.2M10 18h.2M14 18h.2',
  adjust: 'M3 7h3m5 0h10M3 17h10m5 0h3M8.5 4.5a2.5 2.5 0 1 0 .01 0M15.5 14.5a2.5 2.5 0 1 0 .01 0',
  kbd: 'M4 5h16a2 2 0 0 1 2 2v10a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2V7a2 2 0 0 1 2-2M6 9h.1M10 9h.1M14 9h.1M18 9h.1M6 12h.1M10 12h.1M14 12h.1M18 12h.1M8 15h8',
  music: 'M9 17V5l12-2v12M9 9l12-2M9 17a3 3 0 1 1-6 0 3 3 0 0 1 6 0M21 15a3 3 0 1 1-6 0 3 3 0 0 1 6 0',
  film: 'M3 4h18v16H3ZM7 4v16M17 4v16M3 9h4M3 15h4M17 9h4M17 15h4',
  tick: 'M4 12l5 5L20 6',
  settings: 'M10 2h4l.7 2.6 2 .9 2.3-1.2 2.5 3.8-1.9 1.8v4.2l1.9 1.8-2.5 3.8-2.3-1.2-2 .9L14 22h-4l-.7-2.6-2-.9L5 19.7l-2.5-3.8 1.9-1.8V9.9L2.5 8.1 5 4.3l2.3 1.2 2-.9zM12 8.5a3.5 3.5 0 1 0 .01 0',
  back10: 'M2.6 3.2v5h5M2.9 8A9.85 9.85 0 1 1 3.1 16.8',
  fwd10: 'M21.4 3.2v5h-5M21.1 8A9.85 9.85 0 1 0 20.9 16.8',
  power: 'M12 2v9M6 5a9 9 0 1 0 12 0',
  search: 'M17 10a7 7 0 1 1-14 0 7 7 0 1 1 14 0M15.2 15.2L21 21',
  infoTV: 'M4 3h16q2 0 2 2v11q0 2-2 2H4q-2 0-2-2V5q0-2 2-2M9 21h6M12 10v4M12 7h.01',
  dialogue: 'M5 3.5h14A2.5 2.5 0 0 1 21.5 6v9a2.5 2.5 0 0 1-2.5 2.5h-8L6 21v-3.5H5A2.5 2.5 0 0 1 2.5 15V6A2.5 2.5 0 0 1 5 3.5ZM7 8.5h10M7 12.5h6',
  library: 'M7 2.5h10M4.5 5.5h15M4.5 8.5h15A2.5 2.5 0 0 1 22 11v7.5a2.5 2.5 0 0 1-2.5 2.5h-15A2.5 2.5 0 0 1 2 18.5V11a2.5 2.5 0 0 1 2.5-2.5ZM10 12.25v5l4.5-2.5Z',
  save: 'M5 3h11l5 5v13H3V3Zm2 0v6h9V3M7 21v-8h10v8',
  quick: 'M3 8h13l-3.5-3.5M21 16H8l3.5 3.5M3 16h.1M21 8h.1'
};
const $ = selector => document.querySelector(selector);
const each = (selector, fn) => document.querySelectorAll(selector).forEach(fn);
const safe = value => String(value ?? '').replace(/[&<>"']/g, c =>
  ({'&':'&amp;', '<':'&lt;', '>':'&gt;', '"':'&quot;', "'":'&#39;'})[c]);
let locale = document.documentElement.dataset.kodiLanguage || 'en_gb';
try { locale = localStorage.getItem('cb1-studio-language') || locale; } catch {}
locale = locale.toLowerCase().replace('-', '_');
const languages = ["fr","de","es","it","nl","hu","pt","pl","ru","tr","ja","ko","zh_cn","zh_tw","pt_br"];
const family = locale.split('_')[0];
const language = languages.includes(locale) ? locale : family === 'zh' ? 'zh_cn' : family;
const column = languages.indexOf(language);
document.documentElement.lang = column < 0 ? 'en' : language.replace('_', '-');

// Keep the remote self-contained so a Studio login is never needed for labels.
const messages = {
  "Music": ["Musique", "Musik", "Música", "Musica", "Muziek", "Zene", "Música", "Muzyka", "Музыка", "Müzik", "音楽", "음악", "音乐", "音樂", "Música"],
  "Queue": ["File de lecture", "Warteschlange", "Cola", "Coda", "Wachtrij", "Lejátszási sor", "Fila", "Kolejka", "Очередь", "Sıra", "キュー", "재생 대기열", "播放队列", "播放佇列", "Fila"],
  "Previous track": ["Piste précédente", "Vorheriger Titel", "Pista anterior", "Brano precedente", "Vorig nummer", "Előző szám", "Faixa anterior", "Poprzedni utwór", "Предыдущий трек", "Önceki parça", "前の曲", "이전 곡", "上一首", "上一首", "Faixa anterior"],
  "Next track": ["Piste suivante", "Nächster Titel", "Pista siguiente", "Brano successivo", "Volgend nummer", "Következő szám", "Faixa seguinte", "Następny utwór", "Следующий трек", "Sonraki parça", "次の曲", "다음 곡", "下一首", "下一首", "Próxima faixa"],
  "Shuffle": ["Aléatoire", "Zufällig", "Aleatorio", "Casuale", "Willekeurig", "Keverés", "Aleatório", "Losowo", "Вразброс", "Karıştır", "シャッフル", "셔플", "随机播放", "隨機播放", "Aleatório"],
  "Repeat": ["Répéter", "Wiederholen", "Repetir", "Ripeti", "Herhalen", "Ismétlés", "Repetir", "Powtarzaj", "Повтор", "Tekrar", "リピート", "반복", "重复", "重複", "Repetir"],
  "All": ["Tout", "Alle", "Todo", "Tutti", "Alles", "Mind", "Tudo", "Wszystko", "Все", "Tümü", "すべて", "전체", "全部", "全部", "Tudo"],
  "Artists": ["Artistes", "Interpreten", "Artistas", "Artisti", "Artiesten", "Előadók", "Artistas", "Wykonawcy", "Исполнители", "Sanatçılar", "アーティスト", "아티스트", "艺术家", "演出者", "Artistas"],
  "Albums": ["Albums", "Alben", "Álbumes", "Album", "Albums", "Albumok", "Álbuns", "Albumy", "Альбомы", "Albümler", "アルバム", "앨범", "专辑", "專輯", "Álbuns"],
  "Songs": ["Titres", "Titel", "Canciones", "Brani", "Nummers", "Számok", "Faixas", "Utwory", "Песни", "Şarkılar", "曲", "노래", "歌曲", "歌曲", "Faixas"],
  "Genres": ["Genres", "Genres", "Géneros", "Generi", "Genres", "Műfajok", "Géneros", "Gatunki", "Жанры", "Türler", "ジャンル", "장르", "流派", "類型", "Gêneros"],
  "Recent": ["Récents", "Neu", "Recientes", "Recenti", "Recent", "Legutóbbi", "Recentes", "Ostatnie", "Недавние", "Son eklenenler", "最近追加", "최근 추가", "最近添加", "最近加入", "Recentes"],
  "Playlists": ["Listes", "Wiedergabelisten", "Listas", "Playlist", "Afspeellijsten", "Lejátszási listák", "Listas", "Listy", "Плейлисты", "Listeler", "プレイリスト", "재생목록", "播放列表", "播放清單", "Listas"],
  "Theme": ["Thème", "Design", "Tema", "Tema", "Thema", "Téma", "Tema", "Motyw", "Тема", "Tema", "テーマ", "테마", "主题", "主題", "Tema"],
  "Follow Kodi": ["Suivre Kodi", "Wie Kodi", "Usar Kodi", "Come Kodi", "Kodi volgen", "Kodi követése", "Seguir o Kodi", "Jak w Kodi", "Как в Kodi", "Kodi’yi izle", "Kodi に合わせる", "Kodi 설정 사용", "跟随 Kodi", "跟隨 Kodi", "Seguir o Kodi"],
  "Window borders": ["Bordures des fenêtres", "Fensterrahmen", "Bordes de ventana", "Bordi delle finestre", "Vensterranden", "Ablakkeretek", "Bordas das janelas", "Obramowania okien", "Рамки окон", "Pencere kenarlıkları", "ウィンドウの枠線", "창 테두리", "窗口边框", "視窗邊框", "Bordas das janelas"],
  "No": ["Non", "Aus", "No", "No", "Uit", "Ki", "Não", "Nie", "Нет", "Hayır", "オフ", "끄기", "关", "關", "Não"],
  "Yes": ["Oui", "Ein", "Sí", "Sì", "Aan", "Be", "Sim", "Tak", "Да", "Evet", "オン", "켜기", "开", "開", "Sim"],
  "Playback panels only": ["Lecture uniquement", "Nur Wiedergabe", "Solo en reproducción", "Solo in riproduzione", "Alleen bij afspelen", "Csak lejátszáskor", "Só na reprodução", "Tylko odtwarzanie", "При просмотре", "Yalnız oynatmada", "再生時のみ", "재생 중에만", "仅播放时", "僅播放時", "Só na reprodução"],
  "Only on this device": ["Sur cet appareil uniquement", "Nur auf diesem Gerät", "Solo en este dispositivo", "Solo su questo dispositivo", "Alleen op dit apparaat", "Csak ezen az eszközön", "Só neste dispositivo", "Tylko na tym urządzeniu", "Только на этом устройстве", "Yalnız bu cihazda", "この端末のみ", "이 기기에서만", "仅此设备", "僅此裝置", "Só neste dispositivo"],

  "Playback changed": ["La lecture a changé","Wiedergabe geändert","Cambió la reproducción","Riproduzione cambiata","Afspelen gewijzigd","A lejátszás megváltozott","Reprodução alterada","Zmieniono odtwarzanie","Воспроизведение изменилось","Oynatma değişti","再生内容が変わりました","재생 항목이 변경되었습니다","播放内容已更改","播放內容已變更","Reprodução alterada"],
  "Open the Kodi keyboard first": ["Ouvrez d’abord le clavier dans Kodi","Zuerst die Kodi-Tastatur öffnen","Abre primero el teclado de Kodi","Apri prima la tastiera di Kodi","Open eerst het Kodi-toetsenbord","Előbb nyisd meg a Kodi billentyűzetét","Abra primeiro o teclado do Kodi","Najpierw otwórz klawiaturę Kodi","Сначала откройте клавиатуру Kodi","Önce Kodi klavyesini açın","先にKodiのキーボードを開いてください","먼저 Kodi 키보드를 여세요","请先打开 Kodi 键盘","請先開啟 Kodi 鍵盤","Abra primeiro o teclado do Kodi"],
  "Volume controlled by the receiver": ["Volume géré par l’ampli","Lautstärke am Receiver regeln","El receptor controla el volumen","Volume gestito dal ricevitore","Volume via de receiver","A hangerőt az erősítő vezérli","Volume controlado pelo recetor","Głośność reguluje amplituner","Громкость регулируется на ресивере","Ses düzeyini alıcı denetliyor","音量はアンプで調整します","리시버에서 음량을 조절하세요","音量由功放控制","音量由擴大機控制","Volume controlado pelo receptor"],
  "Unavailable on this TV": ["Indisponible sur ce téléviseur","Auf diesem TV nicht verfügbar","No disponible en este TV","Non disponibile su questa TV","Niet beschikbaar op deze tv","Ezen a tévén nem érhető el","Indisponível nesta TV","Niedostępne na tym telewizorze","Недоступно на этом ТВ","Bu TV’de kullanılamıyor","このテレビでは利用できません","이 TV에서 사용할 수 없습니다","此电视不支持","此電視不支援","Indisponível nesta TV"],
  "TV settings changed. Refresh first.": ["Les réglages ont changé. Actualisez la page.","TV-Einstellungen geändert. Zuerst aktualisieren.","Han cambiado los ajustes. Actualiza primero.","Impostazioni TV cambiate. Aggiorna prima di procedere.","Tv-instellingen gewijzigd. Vernieuw eerst.","A tévé beállításai megváltoztak. Előbb frissíts.","As definições mudaram. Atualize primeiro.","Ustawienia TV uległy zmianie. Odśwież je.","Настройки ТВ изменились. Сначала обновите их.","TV ayarları değişti. Önce yenileyin.","テレビの設定が変わりました。更新してください。","TV 설정이 바뀌었습니다. 먼저 새로 고치세요.","电视设置已更改，请先刷新。","電視設定已變更，請先重新整理。","Os ajustes mudaram. Atualize primeiro."],
  "Change not confirmed by TV": ["Modification non confirmée par la TV","TV hat die Änderung nicht bestätigt","El TV no confirmó el cambio","Modifica non confermata dalla TV","Wijziging niet bevestigd door de tv","A tévé nem igazolta vissza a módosítást","Alteração não confirmada pela TV","Telewizor nie potwierdził zmiany","ТВ не подтвердил изменение","TV değişikliği onaylamadı","テレビで変更を確認できません","TV에서 변경이 확인되지 않았습니다","电视未确认更改","電視未確認變更","Alteração não confirmada pela TV"],
  "Forget the previous TV before pairing another one.": ["Oubliez la TV précédente avant d’en associer une autre.","Entferne vor dem Koppeln den bisherigen TV.","Desvincula el TV anterior antes de enlazar otro.","Rimuovi la TV precedente prima di associarne un’altra.","Verwijder de vorige tv voor je een andere koppelt.","Új tévé párosítása előtt töröld az előzőt.","Remova a TV anterior antes de emparelhar outra.","Przed parowaniem usuń poprzedni telewizor.","Сначала удалите предыдущий ТВ.","Yeni bir TV eşleştirmeden önce öncekini kaldırın.","以前のテレビの登録を解除してください。","기존 TV 등록을 해제한 뒤 연결하세요.","配对新电视前请先移除原来的电视。","配對新電視前請先移除原來的電視。","Remova a TV anterior antes de parear outra."],
  "Pairing declined": ["Association refusée","Kopplung abgelehnt","Vinculación rechazada","Associazione rifiutata","Koppeling geweigerd","Párosítás elutasítva","Emparelhamento recusado","Odrzucono parowanie","Сопряжение отклонено","Eşleştirme reddedildi","ペアリングが拒否されました","페어링 거부됨","配对被拒绝","配對遭拒","Pareamento recusado"],
  "Check the TV and pair again": ["Vérifiez la TV et renouvelez l’association","TV prüfen und erneut koppeln","Comprueba el TV y vuelve a vincularlo","Controlla la TV e ripeti l’associazione","Controleer de tv en koppel opnieuw","Ellenőrizd a tévét és párosítsd újra","Verifique a TV e volte a emparelhar","Sprawdź telewizor i sparuj ponownie","Проверьте ТВ и повторите сопряжение","TV’yi kontrol edip tekrar eşleştirin","テレビを確認して再度ペアリングしてください","TV를 확인하고 다시 연결하세요","请检查电视并重新配对","請檢查電視並重新配對","Verifique a TV e tente parear novamente"],
  "Enter the TV MAC address to wake it": ["Ajoutez l’adresse MAC de la TV pour la réveiller","Zum Einschalten die MAC-Adresse des TVs eingeben","Introduce la dirección MAC del TV para encenderlo","Inserisci il MAC della TV per accenderla","Voer het MAC-adres van de tv in om deze te wekken","Az ébresztéshez add meg a tévé MAC-címét","Indique o endereço MAC da TV para a ligar","Podaj adres MAC telewizora, aby go wybudzić","Для включения укажите MAC-адрес ТВ","Uyandırmak için TV’nin MAC adresini girin","起動にはテレビのMACアドレスが必要です","TV를 켜려면 MAC 주소를 입력하세요","请输入电视的 MAC 地址以唤醒电视","請輸入電視的 MAC 位址以喚醒電視","Indique o endereço MAC da TV para a ligar"],
  "TV unavailable": ["TV indisponible","TV nicht verfügbar","TV no disponible","TV non disponibile","Tv niet beschikbaar","A tévé nem érhető el","TV indisponível","TV niedostępny","ТВ недоступен","TV’ye ulaşılamıyor","テレビに接続できません","TV에 연결할 수 없습니다","电视不可用","電視無法使用","TV indisponível"],
  "Analyzer unavailable": ["Analyseur indisponible","Analyse nicht verfügbar","Analizador no disponible","Analizzatore non disponibile","Analyse niet beschikbaar","Az elemző nem érhető el","Analisador indisponível","Analizator niedostępny","Анализатор недоступен","Analiz kullanılamıyor","解析できません","분석기 사용 불가","分析器不可用","分析器無法使用","Analisador indisponível"],
  "The default has changed. Check it and try again.": ["Le choix par défaut a changé. Vérifiez-le avant de réessayer.","Standard geändert. Bitte prüfen und erneut versuchen.","El ajuste predeterminado cambió. Revísalo y vuelve a intentarlo.","Il valore predefinito è cambiato. Controlla e riprova.","De standaard is gewijzigd. Controleer en probeer opnieuw.","Az alapérték megváltozott. Ellenőrizd, majd próbáld újra.","A predefinição mudou. Verifique e tente novamente.","Zmieniono ustawienie domyślne. Sprawdź i spróbuj ponownie.","Настройка по умолчанию изменилась. Проверьте и повторите.","Varsayılan değişti. Kontrol edip tekrar deneyin.","既定の設定が変わりました。確認してやり直してください。","기본값이 변경되었습니다. 확인 후 다시 시도하세요.","默认值已更改，请检查后重试。","預設值已變更，請檢查後重試。","O padrão mudou. Confira e tente novamente."],
  "Could not save the default.": ["Impossible d’enregistrer le choix par défaut.","Standard konnte nicht gespeichert werden.","No se pudo guardar el ajuste predeterminado.","Impossibile salvare il valore predefinito.","Standaard opslaan mislukt.","Az alapérték mentése sikertelen.","Não foi possível guardar a predefinição.","Nie udało się zapisać ustawienia domyślnego.","Не удалось сохранить настройку по умолчанию.","Varsayılan kaydedilemedi.","既定の設定を保存できません。","기본값을 저장할 수 없습니다.","无法保存默认值。","無法儲存預設值。","Não foi possível salvar o padrão."],
  "Check the value": ["Vérifiez la valeur","Wert prüfen","Comprueba el valor","Controlla il valore","Controleer de waarde","Ellenőrizd az értéket","Verifique o valor","Sprawdź wartość","Проверьте значение","Değeri kontrol edin","値を確認してください","값을 확인하세요","请检查输入值","請檢查輸入值","Verifique o valor"],
  "Check the CB1 Remote service in Kodi": ["Vérifiez le service CB1 Remote dans Kodi","CB1 Remote-Dienst in Kodi prüfen","Comprueba el servicio CB1 Remote en Kodi","Controlla il servizio CB1 Remote in Kodi","Controleer de CB1 Remote-service in Kodi","Ellenőrizd a CB1 Remote szolgáltatást a Kodiban","Verifique o serviço CB1 Remote no Kodi","Sprawdź usługę CB1 Remote w Kodi","Проверьте службу CB1 Remote в Kodi","Kodi’de CB1 Remote hizmetini kontrol edin","KodiでCB1 Remoteサービスを確認してください","Kodi에서 CB1 Remote 서비스를 확인하세요","请检查 Kodi 中的 CB1 Remote 服务","請檢查 Kodi 中的 CB1 Remote 服務","Verifique o serviço CB1 Remote no Kodi"],
  "Unable to complete the action": ["Action impossible","Aktion fehlgeschlagen","No se pudo completar la acción","Azione non riuscita","Actie mislukt","Sikertelen művelet","A ação falhou","Operacja nie powiodła się","Не удалось выполнить действие","İşlem tamamlanamadı","操作に失敗しました","작업을 완료하지 못했습니다","操作失败","操作失敗","A ação falhou"],
  "Reconnecting to Kodi…": ["Reconnexion à Kodi…","Verbindung zu Kodi wird hergestellt…","Reconectando con Kodi…","Riconnessione a Kodi…","Opnieuw verbinden met Kodi…","Újracsatlakozás a Kodihoz…","A restabelecer a ligação ao Kodi…","Ponowne łączenie z Kodi…","Повторное подключение к Kodi…","Kodi’ye yeniden bağlanılıyor…","Kodiに再接続中…","Kodi에 다시 연결 중…","正在重新连接 Kodi…","正在重新連線 Kodi…","Reconectando ao Kodi…"],
  "Enable CB1 Studio & Remote in Kodi Settings.": ["Activez CB1 Studio & Remote dans les paramètres de Kodi.","CB1 Studio & Remote in Kodi aktivieren.","Activa CB1 Studio & Remote en los ajustes de Kodi.","Attiva CB1 Studio & Remote nelle impostazioni di Kodi.","Schakel CB1 Studio & Remote in bij de Kodi-instellingen.","Engedélyezd a CB1 Studio & Remote funkciót a Kodi beállításaiban.","Ative CB1 Studio & Remote nas definições do Kodi.","Włącz CB1 Studio & Remote w ustawieniach Kodi.","Включите CB1 Studio & Remote в настройках Kodi.","Kodi ayarlarında CB1 Studio & Remote’u açın.","Kodiの設定でCB1 Studio & Remoteを有効にしてください。","Kodi 설정에서 CB1 Studio & Remote를 켜세요.","请在 Kodi 设置中启用 CB1 Studio & Remote。","請在 Kodi 設定中啟用 CB1 Studio & Remote。","Ative CB1 Studio & Remote nas configurações do Kodi."],
  "Connect to Kodi’s local network.": ["Connectez-vous au réseau local de Kodi.","Mit dem lokalen Netzwerk von Kodi verbinden.","Conéctate a la red local de Kodi.","Collegati alla rete locale di Kodi.","Maak verbinding met het lokale netwerk van Kodi.","Csatlakozz a Kodi helyi hálózatához.","Ligue-se à rede local do Kodi.","Połącz się z siecią lokalną Kodi.","Подключитесь к локальной сети Kodi.","Kodi ile aynı yerel ağa bağlanın.","Kodiと同じネットワークに接続してください。","Kodi와 같은 네트워크에 연결하세요.","请连接到 Kodi 所在的局域网。","請連線到 Kodi 所在的區域網路。","Conecte-se à rede local do Kodi."],
  "Back": ["Retour","Zurück","Atrás","Indietro","Terug","Vissza","Voltar","Wstecz","Назад","Geri","戻る","뒤로","返回","返回","Voltar"],
  "Home": ["Accueil","Start","Inicio","Home","Start","Kezdőlap","Início","Start","Главная","Ana sayfa","ホーム","홈","主页","首頁","Início"],
  "Tracks": ["Pistes","Spuren","Pistas","Tracce","Sporen","Sávok","Faixas","Ścieżki","Дорожки","Parçalar","トラック","트랙","轨道","軌道","Faixas"],
  "Remote control": ["Télécommande","Fernbedienung","Mando","Telecomando","Afstandsbediening","Távirányító","Comando","Pilot","Пульт","Kumanda","リモコン","리모컨","遥控器","遙控器","Controle remoto"],
  "Keyboard": ["Clavier","Tastatur","Teclado","Tastiera","Toetsenbord","Billentyűzet","Teclado","Klawiatura","Клавиатура","Klavye","キーボード","키보드","键盘","鍵盤","Teclado"],
  "Kodi library": ["Bibliothèque Kodi","Kodi-Mediathek","Biblioteca de Kodi","Libreria Kodi","Kodi-bibliotheek","Kodi médiatár","Biblioteca Kodi","Biblioteka Kodi","Медиатека Kodi","Kodi kitaplığı","Kodiライブラリ","Kodi 라이브러리","Kodi 媒体库","Kodi 媒體庫","Biblioteca Kodi"],
  "Chapters": ["Chapitres","Kapitel","Capítulos","Capitoli","Hoofdstukken","Fejezetek","Capítulos","Rozdziały","Главы","Bölümler","チャプター","챕터","章节","章節","Capítulos"],
  "Settings": ["Réglages","Einstellungen","Ajustes","Impostazioni","Instellingen","Beállítások","Definições","Ustawienia","Настройки","Ayarlar","設定","설정","设置","設定","Configurações"],
  "LG TV": ["TV LG","LG TV","TV LG","TV LG","LG-tv","LG TV","TV LG","TV LG","ТВ LG","LG TV","LGテレビ","LG TV","LG 电视","LG 電視","TV LG"],
  "Fine adjustments": ["Réglages fins","Feinabstimmung","Ajustes finos","Regolazioni fini","Fijnafstelling","Finomhangolás","Ajustes finos","Dokładna regulacja","Тонкая настройка","İnce ayarlar","微調整","세부 조정","微调","微調","Ajustes finos"],
  "Subtitles": ["Sous-titres","Untertitel","Subtítulos","Sottotitoli","Ondertitels","Feliratok","Legendas","Napisy","Субтитры","Altyazılar","字幕","자막","字幕","字幕","Legendas"],
  "Rendering": ["Rendu","Ausgabe","Salida","Resa audio","Weergave","Hangkimenet","Saída","Dźwięk filmu","Вывод","Ses çıkışı","音声処理","출력","音频渲染","音訊算繪","Saída"],
  "Rendering for this movie": ["Rendu pour ce film","Ausgabe für diesen Film","Salida de audio de esta película","Resa audio per questo film","Audio voor deze film","Hang ehhez a filmhez","Áudio deste filme","Dźwięk tego filmu","Звук для этого фильма","Bu filmin ses çıkışı","この映画の音声処理","이 영화의 오디오 출력","本片的音频渲染","本片的音訊算繪","Áudio deste filme"],
  "Signal Analyzer": ["Analyseur de signal","Signalanalyse","Analizador de señal","Analisi del segnale","Signaalanalyse","Jelelemző","Analisador de sinal","Analizator sygnału","Анализатор сигнала","Sinyal analizi","信号解析","신호 분석기","信号分析器","訊號分析器","Analisador de sinal"],
  "Close": ["Fermer","Schließen","Cerrar","Chiudi","Sluiten","Bezárás","Fechar","Zamknij","Закрыть","Kapat","閉じる","닫기","关闭","關閉","Fechar"],
  "Stop": ["Arrêter","Stopp","Detener","Interrompi","Stoppen","Leállítás","Parar","Zatrzymaj","Остановить","Durdur","停止","정지","停止","停止","Parar"],
  "Menu": ["Menu","Menü","Menú","Menu","Menu","Menü","Menu","Menu","Меню","Menü","メニュー","메뉴","菜单","選單","Menu"],
  "Volume": ["Volume","Lautstärke","Volumen","Volume","Volume","Hangerő","Volume","Głośność","Громкость","Ses düzeyi","音量","음량","音量","音量","Volume"],
  "Mute": ["Couper le son","Stumm","Silenciar","Silenzia","Dempen","Némítás","Silenciar","Wycisz","Без звука","Sessiz","消音","음소거","静音","靜音","Silenciar"],
  "Library": ["Bibliothèque","Mediathek","Biblioteca","Libreria","Bibliotheek","Médiatár","Biblioteca","Biblioteka","Медиатека","Kitaplık","ライブラリ","라이브러리","媒体库","媒體庫","Biblioteca"],
  "Seek": ["Position","Spulen","Desplazarse","Cerca posizione","Spoelen","Tekerés","Procurar posição","Przewiń","Перемотка","Sar","シーク","탐색","跳转","跳轉","Procurar posição"],
  "Previous chapter": ["Chapitre précédent","Vorheriges Kapitel","Capítulo anterior","Capitolo precedente","Vorig hoofdstuk","Előző fejezet","Capítulo anterior","Poprzedni rozdział","Предыдущая глава","Önceki bölüm","前のチャプター","이전 챕터","上一章","上一章","Capítulo anterior"],
  "Next chapter": ["Chapitre suivant","Nächstes Kapitel","Capítulo siguiente","Capitolo successivo","Volgend hoofdstuk","Következő fejezet","Capítulo seguinte","Następny rozdział","Следующая глава","Sonraki bölüm","次のチャプター","다음 챕터","下一章","下一章","Capítulo seguinte"],
  "Kodi home": ["Accueil Kodi","Kodi-Startseite","Inicio de Kodi","Home di Kodi","Kodi-startscherm","Kodi kezdőlap","Início do Kodi","Ekran główny Kodi","Главная Kodi","Kodi ana sayfası","Kodiホーム","Kodi 홈","Kodi 主页","Kodi 首頁","Início do Kodi"],
  "Nothing playing": ["Aucune lecture","Keine Wiedergabe","Sin reproducción","Nessuna riproduzione","Er speelt niets","Nincs lejátszás","Nada em reprodução","Nic nie jest odtwarzane","Нет воспроизведения","Oynatılmıyor","再生していません","재생 중인 항목 없음","暂无播放","目前未播放","Nada em reprodução"],
  "LG TV unavailable": ["TV LG indisponible","LG TV nicht verfügbar","TV LG no disponible","TV LG non disponibile","LG-tv niet beschikbaar","Az LG TV nem érhető el","TV LG indisponível","TV LG niedostępny","ТВ LG недоступен","LG TV’ye ulaşılamıyor","LGテレビに接続できません","LG TV에 연결할 수 없습니다","LG 电视不可用","LG 電視無法使用","TV LG indisponível"],
  "Play": ["Lecture","Abspielen","Reproducir","Riproduci","Afspelen","Lejátszás","Reproduzir","Odtwórz","Смотреть","Oynat","再生","재생","播放","播放","Reproduzir"],
  "Chapter ": ["Chap. ","Kap. ","Cap. ","Cap. ","Hfdst. ","Fej. ","Cap. ","Rozdz. ","Гл. ","Böl. ","チャプター ","챕터 ","章节 ","章節 ","Cap. "],
  "Off": ["Désactivé","Aus","Desactivado","Disattivato","Uit","Ki","Desativado","Wył.","Выкл.","Kapalı","オフ","끔","关闭","關閉","Desativado"],
  "Forced": ["Forcés","Erzwungen","Forzados","Forzati","Geforceerd","Kényszerített","Forçadas","Wymuszone","Принудительные","Zorunlu","強制","강제","强制","強制","Forçadas"],
  "Delay": ["Décalage","Versatz","Retardo","Ritardo","Vertraging","Késleltetés","Atraso","Opóźnienie","Задержка","Gecikme","遅延","지연","延迟","延遲","Atraso"],
  "Reset delay": ["Réinitialiser le décalage","Versatz zurücksetzen","Restablecer retardo","Azzera ritardo","Vertraging herstellen","Késleltetés törlése","Repor atraso","Wyzeruj opóźnienie","Сбросить задержку","Gecikmeyi sıfırla","遅延をリセット","지연 초기화","重置延迟","重設延遲","Redefinir atraso"],
  "Visualisation and analysis only": ["Visualisation et analyse uniquement","Nur Anzeige und Analyse","Solo visualización y análisis","Solo visualizzazione e analisi","Alleen visualisatie en analyse","Csak megjelenítés és elemzés","Apenas visualização e análise","Tylko wizualizacja i analiza","Только визуализация и анализ","Yalnızca görselleştirme ve analiz","表示と解析のみ","시각화 및 분석 전용","仅用于可视化和分析","僅供視覺化與分析","Apenas visualização e análise"],
  "Omniphony · Speakers": ["Omniphony · Enceintes","Omniphony · Lautsprecher","Omniphony · Altavoces","Omniphony · Diffusori","Omniphony · Luidsprekers","Omniphony · Hangszórók","Omniphony · Colunas","Omniphony · Głośniki","Omniphony · Колонки","Omniphony · Hoparlör","Omniphony · スピーカー","Omniphony · 스피커","Omniphony · 音箱","Omniphony · 喇叭","Omniphony · Caixas de som"],
  "Omniphony · Headphones": ["Omniphony · Casque","Omniphony · Kopfhörer","Omniphony · Auriculares","Omniphony · Cuffie","Omniphony · Hoofdtelefoon","Omniphony · Fejhallgató","Omniphony · Auscultadores","Omniphony · Słuchawki","Omniphony · Наушники","Omniphony · Kulaklık","Omniphony · ヘッドホン","Omniphony · 헤드폰","Omniphony · 耳机","Omniphony · 耳機","Omniphony · Fones de ouvido"],
  "Waiting for audio": ["En attente du signal audio","Warte auf Audio","Esperando audio","In attesa dell’audio","Wachten op audio","Várakozás a hangra","A aguardar áudio","Oczekiwanie na dźwięk","Ожидание звука","Ses bekleniyor","音声待機中","오디오 대기 중","等待音频","等待音訊","Aguardando áudio"],
  "Omniphony unavailable · Kodi is handling audio": ["Omniphony indisponible · Kodi assure le rendu audio","Omniphony nicht verfügbar · Kodi übernimmt die Tonausgabe","Omniphony no disponible · Kodi gestiona el audio","Omniphony non disponibile · Audio gestito da Kodi","Omniphony niet beschikbaar · Kodi verwerkt de audio","Az Omniphony nem érhető el · A hangot a Kodi kezeli","Omniphony indisponível · O Kodi gere o áudio","Omniphony niedostępne · Dźwięk obsługuje Kodi","Omniphony недоступен · Звук обрабатывает Kodi","Omniphony kullanılamıyor · Sesi Kodi işliyor","Omniphonyを利用できないためKodiで音声を処理します","Omniphony를 사용할 수 없어 Kodi에서 오디오 처리 중","Omniphony 不可用，音频由 Kodi 处理","Omniphony 無法使用，音訊由 Kodi 處理","Omniphony indisponível · Kodi processa o áudio"],
  "This playback cannot switch audio renderer.": ["Impossible de changer le rendu audio pendant cette lecture.","Bei dieser Wiedergabe ist kein Wechsel der Tonausgabe möglich.","No se puede cambiar de motor de audio en esta reproducción.","Non è possibile cambiare motore audio durante questa riproduzione.","Je kunt tijdens deze weergave de audiomotor niet wijzigen.","Lejátszás közben itt nem lehet hangfeldolgozót váltani.","Não é possível mudar o motor de áudio nesta reprodução.","Nie można teraz zmienić silnika dźwięku.","Нельзя сменить обработчик звука при этом воспроизведении.","Bu oynatmada ses motoru değiştirilemiyor.","この再生中は音声処理を切り替えられません。","현재 재생 중에는 오디오 엔진을 전환할 수 없습니다.","当前播放无法切换音频渲染器。","播放時無法切換音訊算繪器。","Não é possível mudar o motor de áudio nesta reprodução."],
  "Room correction": ["Correction de pièce","Raumkorrektur","Corrección de sala","Correzione ambientale","Ruimtecorrectie","Szobakorrekció","Correção de sala","Korekcja akustyki","Коррекция помещения","Oda düzeltmesi","室内音響補正","공간 보정","房间校正","房間校正","Correção de sala"],
  "Active": ["Active","Aktiv","Activa","Attiva","Actief","Aktív","Ativa","Aktywna","Вкл.","Etkin","有効","활성","已启用","已啟用","Ativa"],
  "Inactive": ["Inactive","Inaktiv","Inactiva","Inattiva","Inactief","Inaktív","Inativa","Nieaktywna","Выкл.","Kapalı","無効","비활성","未启用","未啟用","Inativa"],
  "Default choice": ["Choix par défaut","Standard","Predeterminado","Predefinito","Standaard","Alapértelmezés","Predefinição","Domyślnie","По умолчанию","Varsayılan","既定の設定","기본 설정","默认选项","預設選項","Padrão"],
  "Use as default": ["Utiliser par défaut","Als Standard","Por defecto","Usa come predefinito","Als standaard","Legyen az alapérték","Predefinir","Ustaw domyślnie","По умолчанию","Varsayılan yap","既定にする","기본값으로 설정","设为默认","設為預設","Usar como padrão"],
  "Return to ": ["Revenir à ","Zurück zu ","Volver a ","Torna a ","Terug naar ","Vissza ide: ","Voltar a ","Wróć do ","Вернуть ","Geri dön: ","元に戻す ","기존 설정으로 ","恢复为 ","還原為 ","Voltar a "],
  "Only for this movie": ["Ce film uniquement","Nur für diesen Film","Solo esta película","Solo per questo film","Alleen voor deze film","Csak ehhez a filmhez","Só neste filme","Tylko ten film","Только этот фильм","Yalnızca bu film","この映画のみ","이 영화에만 적용","仅限本片","僅限本片","Só neste filme"],
  "Output": ["Sortie","Ausgabe","Salida","Uscita","Uitvoer","Kimenet","Saída","Wyjście","Выход","Çıkış","出力","출력","输出","輸出","Saída"],
  "Sign in to CB1 Studio": ["Se connecter à CB1 Studio","Bei CB1 Studio anmelden","Iniciar sesión en CB1 Studio","Accedi a CB1 Studio","Aanmelden bij CB1 Studio","Belépés a CB1 Studio felületére","Iniciar sessão no CB1 Studio","Zaloguj się do CB1 Studio","Войти в CB1 Studio","CB1 Studio’da oturum açın","CB1 Studioにログイン","CB1 Studio 로그인","登录 CB1 Studio","登入 CB1 Studio","Entrar no CB1 Studio"],
  "Audio rendering unavailable": ["Rendu audio indisponible","Audioausgabe nicht verfügbar","Salida de audio no disponible","Resa audio non disponibile","Audio-uitvoer niet beschikbaar","A hangkimenet nem érhető el","Saída de áudio indisponível","Wyjście audio niedostępne","Вывод звука недоступен","Ses çıkışı kullanılamıyor","音声処理を利用できません","오디오 출력 사용 불가","音频渲染不可用","無法使用音訊算繪","Saída de áudio indisponível"],
  "Refresh": ["Actualiser","Aktualisieren","Actualizar","Aggiorna","Vernieuwen","Frissítés","Atualizar","Odśwież","Обновить","Yenile","更新","새로 고침","刷新","重新整理","Atualizar"],
  "Type in Kodi": ["Écrire dans Kodi","In Kodi eingeben","Escribir en Kodi","Scrivi in Kodi","Typ in Kodi","Beírás a Kodiba","Escrever no Kodi","Wpisz w Kodi","Ввести в Kodi","Kodi’ye yaz","Kodiに入力","Kodi에 입력","在 Kodi 中输入","在 Kodi 中輸入","Escrever no Kodi"],
  "Send to Kodi": ["Envoyer à Kodi","An Kodi senden","Enviar a Kodi","Invia a Kodi","Naar Kodi sturen","Küldés a Kodiba","Enviar para o Kodi","Wyślij do Kodi","Отправить в Kodi","Kodi’ye gönder","Kodiに送信","Kodi로 전송","发送到 Kodi","傳送至 Kodi","Enviar para o Kodi"],
  "Search your library": ["Rechercher dans la bibliothèque","Mediathek durchsuchen","Buscar en la biblioteca","Cerca nella libreria","Bibliotheek doorzoeken","Keresés a médiatárban","Pesquisar na biblioteca","Przeszukaj bibliotekę","Искать в медиатеке","Kitaplıkta ara","ライブラリを検索","라이브러리 검색","搜索媒体库","搜尋媒體庫","Pesquisar na biblioteca"],
  "Search": ["Rechercher","Suchen","Buscar","Cerca","Zoeken","Keresés","Pesquisar","Szukaj","Поиск","Ara","検索","검색","搜索","搜尋","Pesquisar"],
  "Movies": ["Films","Filme","Películas","Film","Films","Filmek","Filmes","Filmy","Фильмы","Filmler","映画","영화","电影","電影","Filmes"],
  "TV shows": ["Séries","Serien","Series","Serie TV","Series","Sorozatok","Séries","Seriale","Сериалы","Diziler","テレビ番組","TV 프로그램","电视剧","電視劇","Séries"],
  "Episodes": ["Épisodes","Folgen","Episodios","Episodi","Afleveringen","Epizódok","Episódios","Odcinki","Серии","Bölümler","エピソード","에피소드","剧集","單集","Episódios"],
  "Resume at ": ["Reprendre à ","Weiter ab ","Seguir en ","Riprendi da ","Verder op ","Folytatás: ","Retomar em ","Wznów od ","Продолжить с ","Devam et: ","再開 ","이어보기 ","继续播放 ","繼續播放 ","Retomar em "],
  "Continue watching": ["Reprendre la lecture","Weiterschauen","Seguir viendo","Continua a guardare","Verder kijken","Folytatás","Continuar a ver","Oglądaj dalej","Продолжить просмотр","İzlemeye devam et","視聴を続ける","시청 중인 콘텐츠","继续观看","繼續觀看","Continuar assistindo"],
  "No results": ["Aucun résultat","Keine Treffer","Sin resultados","Nessun risultato","Geen resultaten","Nincs találat","Sem resultados","Brak wyników","Ничего не найдено","Sonuç yok","結果なし","검색 결과 없음","无结果","查無結果","Sem resultados"],
  "More": ["Suite","Mehr","Más","Altro","Meer","Továbbiak","Mais","Więcej","Ещё","Daha fazla","もっと見る","더 보기","更多","更多","Mais"],
  "Library unavailable": ["Bibliothèque indisponible","Mediathek nicht verfügbar","Biblioteca no disponible","Libreria non disponibile","Bibliotheek niet beschikbaar","A médiatár nem érhető el","Biblioteca indisponível","Biblioteka niedostępna","Медиатека недоступна","Kitaplık kullanılamıyor","ライブラリを利用できません","라이브러리 사용 불가","媒体库不可用","媒體庫無法使用","Biblioteca indisponível"],
  "Retry": ["Réessayer","Erneut versuchen","Reintentar","Riprova","Opnieuw","Újra","Tentar novamente","Spróbuj ponownie","Повторить","Yeniden dene","再試行","다시 시도","重试","重試","Tentar novamente"],
  "Specials": ["Hors-série","Extras","Especiales","Speciali","Specials","Különkiadások","Especiais","Odcinki specjalne","Спецвыпуски","Özel bölümler","特別編","스페셜","特别篇","特別篇","Especiais"],
  "Season ": ["Saison ","Staffel ","Temporada ","Stagione ","Seizoen ","Évad ","Temporada ","Sezon ","Сезон ","Sezon ","シーズン ","시즌 ","季 ","季 ","Temporada "],
  "Movie": ["Film","Film","Película","Film","Film","Film","Filme","Film","Фильм","Film","映画","영화","电影","電影","Filme"],
  "Replaces ": ["Remplace ","Ersetzt ","Sustituye a ","Sostituisce ","Vervangt ","Ehelyett: ","Substitui ","Zastąpi ","Вместо ","Yerine ","再生を切り替え ","기존 재생 항목 ","将替换 ","將取代 ","Substitui "],
  "Start over": ["Depuis le début","Von vorn","Desde el inicio","Dall’inizio","Opnieuw starten","Elölről","Do início","Od początku","Сначала","Baştan başla","最初から","처음부터","从头播放","從頭播放","Do início"],
  "Seasons": ["Saisons","Staffeln","Temporadas","Stagioni","Seizoenen","Évadok","Temporadas","Sezony","Сезоны","Sezonlar","シーズン","시즌","季度","所有季數","Temporadas"],
  "Details unavailable": ["Détails indisponibles","Details nicht verfügbar","Detalles no disponibles","Dettagli non disponibili","Details niet beschikbaar","Nincsenek részletek","Detalhes indisponíveis","Szczegóły niedostępne","Описание недоступно","Ayrıntılar kullanılamıyor","詳細を取得できません","상세 정보 없음","暂无详情","無詳細資料","Detalhes indisponíveis"],
  "Searching the local network…": ["Recherche sur le réseau local…","Suche im lokalen Netzwerk…","Buscando en la red local…","Ricerca nella rete locale…","Lokaal netwerk doorzoeken…","Keresés a helyi hálózaton…","A pesquisar na rede local…","Przeszukiwanie sieci lokalnej…","Поиск в локальной сети…","Yerel ağ aranıyor…","ネットワークを検索中…","로컬 네트워크 검색 중…","正在搜索局域网…","正在搜尋區域網路…","Procurando na rede local…"],
  "No TV found. Check that it’s on and connected to the same network.": ["Aucune TV trouvée. Vérifiez qu’elle est allumée et sur le même réseau.","Kein TV gefunden. Ist er eingeschaltet und im selben Netzwerk?","No se encontró el TV. Comprueba que está encendido y en la misma red.","TV non trovata. Verifica che sia accesa e sulla stessa rete.","Geen tv gevonden. Staat de tv aan op hetzelfde netwerk?","Nincs tévé. Ellenőrizd, hogy be van kapcsolva és ugyanarra a hálózatra csatlakozik.","TV não encontrada. Verifique se está ligada e na mesma rede.","Nie znaleziono TV. Sprawdź, czy jest włączony i połączony z tą samą siecią.","ТВ не найден. Убедитесь, что он включён и подключён к той же сети.","TV bulunamadı. TV’nin açık ve aynı ağa bağlı olduğundan emin olun.","テレビが見つかりません。電源とネットワークを確認してください。","TV를 찾지 못했습니다. TV가 켜져 있고 같은 네트워크에 있는지 확인하세요.","未找到电视，请确认电视已开启并连接至同一网络。","找不到電視，請確認電視已開啟且連線到同一網路。","TV não encontrada. Verifique se está ligada e na mesma rede."],
  "Search unavailable. Enter the TV’s IP address.": ["Recherche indisponible. Saisissez l’adresse IP de la TV.","Suche nicht verfügbar. IP-Adresse des TVs eingeben.","Búsqueda no disponible. Introduce la IP del TV.","Ricerca non disponibile. Inserisci l’IP della TV.","Zoeken niet mogelijk. Voer het IP-adres van de tv in.","Nem lehet keresni. Add meg a tévé IP-címét.","Pesquisa indisponível. Indique o IP da TV.","Wyszukiwanie niedostępne. Podaj adres IP telewizora.","Поиск недоступен. Введите IP-адрес ТВ.","Arama yapılamıyor. TV’nin IP adresini girin.","検索できません。テレビのIPアドレスを入力してください。","검색할 수 없습니다. TV의 IP 주소를 입력하세요.","无法搜索，请输入电视的 IP 地址。","無法搜尋，請輸入電視的 IP 位址。","Pesquisa indisponível. Indique o IP da TV."],
  "Enter the TV’s local IPv4 address.": ["Saisissez l’adresse IPv4 locale de la TV.","Lokale IPv4-Adresse des TVs eingeben.","Introduce la dirección IPv4 local del TV.","Inserisci l’indirizzo IPv4 locale della TV.","Voer het lokale IPv4-adres van de tv in.","Add meg a tévé helyi IPv4-címét.","Indique o endereço IPv4 local da TV.","Podaj lokalny adres IPv4 telewizora.","Введите локальный IPv4-адрес ТВ.","TV’nin yerel IPv4 adresini girin.","テレビのローカルIPv4アドレスを入力してください。","TV의 로컬 IPv4 주소를 입력하세요.","请输入电视的本地 IPv4 地址。","請輸入電視的區域網路 IPv4 位址。","Indique o endereço IPv4 local da TV."],
  "Control an LG TV": ["Contrôler une TV LG","LG TV steuern","Controlar un TV LG","Controlla una TV LG","LG-tv bedienen","LG TV vezérlése","Controlar uma TV LG","Steruj TV LG","Управлять ТВ LG","LG TV’yi denetle","LGテレビを操作","LG TV 제어","控制 LG 电视","控制 LG 電視","Controlar uma TV LG"],
  "Reconnect": ["Reconnecter","Neu verbinden","Reconectar","Riconnetti","Opnieuw verbinden","Újracsatlakozás","Voltar a ligar","Połącz ponownie","Подключить снова","Yeniden bağlan","再接続","다시 연결","重新连接","重新連線","Reconectar"],
  "Accept the request on the TV.": ["Acceptez la demande sur la TV.","Anfrage am TV bestätigen.","Acepta la solicitud en el TV.","Accetta la richiesta sulla TV.","Accepteer het verzoek op de tv.","Fogadd el a kérést a tévén.","Aceite o pedido na TV.","Zaakceptuj prośbę na telewizorze.","Подтвердите запрос на ТВ.","İsteği TV’de kabul edin.","テレビで要求を承認してください。","TV에서 요청을 수락하세요.","请在电视上接受请求。","請在電視上接受要求。","Aceite o pedido na TV."],
  "Cancel": ["Annuler","Abbrechen","Cancelar","Annulla","Annuleren","Mégse","Cancelar","Anuluj","Отмена","İptal","キャンセル","취소","取消","取消","Cancelar"],
  "TV IP address": ["Adresse IP de la TV","IP-Adresse des TVs","IP del TV","IP della TV","IP-adres tv","A tévé IP-címe","IP da TV","Adres IP TV","IP-адрес ТВ","TV IP adresi","テレビのIPアドレス","TV IP 주소","电视 IP 地址","電視 IP 位址","IP da TV"],
  "Pair": ["Associer","Koppeln","Vincular","Associa","Koppelen","Párosítás","Emparelhar","Sparuj","Связать","Eşleştir","ペアリング","페어링","配对","配對","Parear"],
  "Power sync over IP": ["Synchronisation par IP","Ein/Aus über IP","Encendido por IP","Accensione via IP","Aan/uit via IP","Tápvezérlés IP-n","Alimentação por IP","Zasilanie przez IP","Питание по IP","IP ile güç eşitleme","IP経由の電源連動","IP 전원 동기화","网络电源同步","網路電源同步","Alimentação por IP"],
  "Kodi HDMI port": ["Prise HDMI de Kodi","HDMI-Port von Kodi","Puerto HDMI de Kodi","Porta HDMI di Kodi","HDMI-poort Kodi","Kodi HDMI-portja","Porta HDMI do Kodi","Port HDMI Kodi","Порт HDMI Kodi","Kodi HDMI bağlantısı","KodiのHDMI端子","Kodi HDMI 포트","Kodi HDMI 端口","Kodi HDMI 連接埠","Porta HDMI do Kodi"],
  "TV MAC address": ["Adresse MAC TV","MAC-Adresse des TVs","MAC del TV","MAC della TV","MAC-adres tv","A tévé MAC-címe","MAC da TV","Adres MAC TV","MAC-адрес ТВ","TV MAC adresi","テレビのMACアドレス","TV MAC 주소","电视 MAC 地址","電視 MAC 位址","MAC da TV"],
  "Wake requires Wake on LAN and the TV MAC address.": ["Le réveil nécessite Wake on LAN et l’adresse MAC de la TV.","Zum Einschalten sind Wake on LAN und die MAC-Adresse des TVs erforderlich.","Para encender el TV se necesitan Wake on LAN y su dirección MAC.","Per l’accensione servono Wake on LAN e l’indirizzo MAC della TV.","Inschakelen vereist Wake on LAN en het MAC-adres van de tv.","Az ébresztéshez Wake on LAN és a tévé MAC-címe szükséges.","Para ligar a TV, ative Wake on LAN e indique o MAC da TV.","Do wybudzenia wymagane są Wake on LAN i adres MAC telewizora.","Для включения требуются Wake on LAN и MAC-адрес ТВ.","Uyandırmak için Wake on LAN ve TV’nin MAC adresi gerekir.","起動にはWake on LANとテレビのMACアドレスが必要です。","TV를 켜려면 Wake on LAN과 TV MAC 주소가 필요합니다.","唤醒电视需要启用 Wake on LAN 并填写电视 MAC 地址。","喚醒需要啟用 Wake on LAN 並填入電視 MAC 位址。","Para ligar a TV, ative Wake on LAN e indique o MAC da TV."],
  "Turn on with Kodi": ["Allumer au démarrage de Kodi","Mit Kodi einschalten","Encender con Kodi","Accendi con Kodi","Inschakelen met Kodi","Bekapcsolás a Kodival","Ligar com o Kodi","Włączaj z Kodi","Включать с Kodi","Kodi ile aç","Kodiと同時に電源オン","Kodi와 함께 켜기","随 Kodi 开机","隨 Kodi 開機","Ligar com o Kodi"],
  "Switch to Kodi on wake": ["Basculer sur Kodi au réveil","Beim Aufwachen zu Kodi wechseln","Mostrar Kodi al encender","Passa a Kodi al risveglio","Bij inschakelen naar Kodi","Váltás a Kodira ébresztéskor","Mudar para o Kodi ao ligar","Po wybudzeniu pokaż Kodi","При включении открыть Kodi","Uyanınca Kodi’ye geç","起動時にKodiを表示","켤 때 Kodi로 전환","唤醒时切换到 Kodi","喚醒時切換至 Kodi","Mudar para o Kodi ao ligar"],
  "Turn off with Kodi on its HDMI port": ["Éteindre avec Kodi si son entrée est active","Am Kodi-HDMI-Port mit Kodi ausschalten","Apagar con Kodi si está en su HDMI","Spegni con Kodi se è sul suo ingresso HDMI","Met Kodi uitschakelen op de Kodi-ingang","Kikapcsolás a Kodival a Kodi HDMI-portján","Desligar com o Kodi na sua porta HDMI","Wyłączaj z Kodi na jego wejściu HDMI","Выключать с Kodi на его входе HDMI","Kodi’nin HDMI girişindeyken Kodi ile kapat","KodiのHDMI入力時は電源オフも連動","Kodi HDMI 입력에서 함께 끄기","使用 Kodi 的 HDMI 输入时随 Kodi 关机","使用 Kodi 的 HDMI 輸入時隨 Kodi 關機","Desligar com o Kodi na sua porta HDMI"],
  "Win + H · Wake TV and show Kodi": ["Win + H · Réveiller la TV et passer sur Kodi","Win + H · TV einschalten und Kodi anzeigen","Win + H · Encender el TV y mostrar Kodi","Win + H · Accendi la TV e mostra Kodi","Win + H · Tv wekken en Kodi tonen","Win + H · Tévé ébresztése és Kodi megjelenítése","Win + H · Ligar TV e mostrar Kodi","Win + H · Wybudź TV i pokaż Kodi","Win + H · Включить ТВ и показать Kodi","Win + H · TV’yi uyandır ve Kodi’yi göster","Win + H · テレビを起動してKodiを表示","Win + H · TV를 켜고 Kodi 표시","Win + H · 唤醒电视并显示 Kodi","Win + H · 喚醒電視並顯示 Kodi","Win + H · Ligar TV e mostrar Kodi"],
  "Forget this TV": ["Oublier la TV","TV entfernen","Desvincular este TV","Rimuovi questa TV","Deze tv vergeten","Tévé elfelejtése","Remover esta TV","Usuń ten TV","Забыть этот ТВ","Bu TV’yi unut","このテレビの登録を解除","이 TV 등록 해제","移除此电视","移除此電視","Remover esta TV"],
  "OLED pixel brightness": ["Luminosité des pixels OLED","OLED-Pixelhelligkeit","Brillo de píxeles OLED","Luminosità pixel OLED","Helderheid OLED-pixels","OLED-képpontok fényereje","Brilho dos píxeis OLED","Jasność pikseli OLED","Яркость пикселей OLED","OLED piksel parlaklığı","OLED画素の明るさ","OLED 픽셀 밝기","OLED 像素亮度","OLED 像素亮度","Brilho dos pixels OLED"],
  "Contrast": ["Contraste","Kontrast","Contraste","Contrasto","Contrast","Kontraszt","Contraste","Kontrast","Контраст","Kontrast","コントラスト","명암","对比度","對比度","Contraste"],
  "Black level": ["Niveau de noir","Schwarzwert","Nivel de negro","Livello del nero","Zwartniveau","Feketeszint","Nível de preto","Poziom czerni","Уровень чёрного","Siyah seviyesi","黒レベル","블랙 레벨","黑电平","黑階","Nível de preto"],
  "Colour depth": ["Profondeur de couleur","Farbtiefe","Profundidad de color","Profondità colore","Kleurdiepte","Színmélység","Profundidade de cor","Głębia kolorów","Глубина цвета","Renk derinliği","色の濃さ","색 농도","色深","色深","Profundidade de cor"],
  "Tint": ["Teinte","Farbton","Tinte","Tinta","Tint","Árnyalat","Matiz","Odcień","Оттенок","Ton","色合い","색조","色调","色調","Matiz"],
  "Sharpness": ["Netteté","Schärfe","Nitidez","Nitidezza","Scherpte","Élesség","Nitidez","Ostrość","Чёткость","Keskinlik","シャープネス","선명도","清晰度","銳利度","Nitidez"],
  "Picture mode": ["Mode image","Bildmodus","Modo de imagen","Modalità immagine","Beeldmodus","Képmód","Modo de imagem","Tryb obrazu","Режим изображения","Görüntü modu","映像モード","화면 모드","图像模式","影像模式","Modo de imagem"],
  "Colour temperature": ["Température de couleur","Farbtemperatur","Temperatura de color","Temperatura colore","Kleurtemperatuur","Színhőmérséklet","Temperatura de cor","Temperatura barw","Цветовая температура","Renk sıcaklığı","色温度","색온도","色温","色溫","Temperatura de cor"],
  "Peak brightness": ["Pic de luminosité","Spitzenhelligkeit","Brillo máximo","Luminosità di picco","Piekhelderheid","Csúcsfényerő","Brilho máximo","Jasność szczytowa","Пиковая яркость","Tepe parlaklığı","ピーク輝度","최대 밝기","峰值亮度","峰值亮度","Brilho máximo"],
  "Noise reduction": ["Réduction du bruit","Rauschfilter","Reducción de ruido","Riduzione rumore","Ruisonderdrukking","Zajcsökkentés","Redução de ruído","Redukcja szumów","Шумоподавление","Gürültü azaltma","ノイズ低減","노이즈 제거","降噪","雜訊抑制","Redução de ruído"],
  "Dolby Vision Cinema": ["Dolby Vision Cinéma","Dolby Vision Kino","Dolby Vision Cine","Dolby Vision Cinema","Dolby Vision Cinema","Dolby Vision Mozi","Dolby Vision Cinema","Dolby Vision Kino","Dolby Vision Кино","Dolby Vision Sinema","Dolby Vision シネマ","Dolby Vision 영화","Dolby Vision 影院","Dolby Vision 電影院","Dolby Vision Cinema"],
  "Dolby Vision Cinema Home": ["Dolby Vision Accueil cinéma","Dolby Vision Kino Home","Dolby Vision Cine en casa","Dolby Vision Cinema Home","Dolby Vision Cinema Home","Dolby Vision Mozi otthon","Dolby Vision Cinema em casa","Dolby Vision Kino domowe","Dolby Vision Домашнее кино","Dolby Vision Ev Sineması","Dolby Vision シネマホーム","Dolby Vision 홈 시네마","Dolby Vision 家庭影院","Dolby Vision 家庭劇院","Dolby Vision Cinema em casa"],
  "On": ["Activé","Ein","Activado","Attivato","Aan","Be","Ativado","Wł.","Вкл.","Açık","オン","켬","开启","開啟","Ativado"],
  "High": ["Élevé","Hoch","Alto","Alto","Hoog","Magas","Alto","Wysoki","Высокий","Yüksek","高","높음","高","高","Alto"],
  "Medium": ["Moyen","Mittel","Medio","Medio","Gemiddeld","Közepes","Médio","Średni","Средний","Orta","中","중간","中","中","Médio"],
  "Low": ["Faible","Niedrig","Bajo","Basso","Laag","Alacsony","Baixo","Niski","Низкий","Düşük","低","낮음","低","低","Baixo"],
  "Wide": ["Étendu","Breit","Amplio","Ampio","Breed","Széles","Alargado","Szeroki","Широкий","Geniş","広色域","넓게","宽","寬","Amplo"],
  "Native": ["Natif","Nativ","Nativo","Nativo","Oorspronkelijk","Natív","Nativo","Natywny","Исходный","Doğal","ネイティブ","기본","原生","原生","Nativo"],
  "Connected": ["Connectée","Verbunden","Conectado","Connessa","Verbonden","Csatlakoztatva","Ligada","Połączono","Подключено","Bağlı","接続中","연결됨","已连接","已連線","Ligada"],
  "Offline": ["Hors ligne","Offline","Sin conexión","Non in linea","Offline","Nincs kapcsolat","Desligada","Rozłączono","Нет связи","Çevrimdışı","オフライン","오프라인","离线","離線","Desligada"],
  "Switch TV to Kodi": ["Passer la TV sur Kodi","TV auf Kodi umschalten","Mostrar Kodi en el TV","Mostra Kodi sulla TV","Tv naar Kodi schakelen","Váltás a Kodira","Mostrar o Kodi na TV","Pokaż Kodi na TV","Показать Kodi на ТВ","TV’de Kodi’yi göster","テレビをKodiに切り替え","TV를 Kodi로 전환","电视切换至 Kodi","電視切換至 Kodi","Mostrar o Kodi na TV"],
  "Picture controls unavailable in this mode": ["Réglages d’image indisponibles dans ce mode","In diesem Modus keine Bildregler","Controles de imagen no disponibles en este modo","Comandi immagine non disponibili in questa modalità","Geen beeldinstellingen in deze modus","Ebben a módban nincs képbeállítás","Controlos de imagem indisponíveis neste modo","Ustawienia obrazu niedostępne w tym trybie","В этом режиме настройки изображения недоступны","Bu modda görüntü ayarları kullanılamıyor","このモードでは画質を調整できません","이 모드에서 화면을 조정할 수 없습니다","此模式无法调节图像","此模式無法調整影像","Controles indisponíveis neste modo"],
  "Undo last adjustment": ["Annuler le dernier réglage","Letzte Änderung zurücknehmen","Deshacer el último ajuste","Annulla ultima modifica","Laatste aanpassing ongedaan maken","Utolsó módosítás visszavonása","Anular o último ajuste","Cofnij ostatnią zmianę","Отменить последнее изменение","Son ayarı geri al","直前の調整を取り消す","마지막 조정 취소","撤销上次调节","復原上次調整","Desfazer último ajuste"],
  "Wake requested": ["Réveil demandé","Einschalten angefordert","Encendido solicitado","Accensione richiesta","Inschakelen aangevraagd","Ébresztés elküldve","Pedido de ativação enviado","Wysłano sygnał wybudzenia","Запрос на включение отправлен","Uyandırma isteği gönderildi","起動信号を送信しました","켜기 요청 전송됨","已发送唤醒请求","已傳送喚醒要求","Comando de ativação enviado"],
  "Up": ["Haut","Oben","Arriba","Su","Omhoog","Fel","Cima","Góra","Вверх","Yukarı","上","위","上","上","Cima"],
  "Right": ["Droite","Rechts","Derecha","Destra","Rechts","Jobbra","Direita","Prawo","Вправо","Sağ","右","오른쪽","右","右","Direita"],
  "Down": ["Bas","Unten","Abajo","Giù","Omlaag","Le","Baixo","Dół","Вниз","Aşağı","下","아래","下","下","Baixo"],
  "Left": ["Gauche","Links","Izquierda","Sinistra","Links","Balra","Esquerda","Lewo","Влево","Sol","左","왼쪽","左","左","Esquerda"],
  "Audio": ["Audio","Audio","Audio","Audio","Audio","Hang","Áudio","Audio","Аудио","Ses","音声","오디오","音频","音訊","Áudio"],
  "Player Info": ["Infos de lecture","Player-Info","Info de reproducción","Info riproduzione","Spelerinfo","Lejátszó adatai","Informações do leitor","Informacje o odtwarzaniu","Данные плеера","Oynatıcı bilgisi","再生情報","재생 정보","播放信息","播放資訊","Dados de reprodução"],
  "Quick Switch": ["Sélection rapide","Schnellwahl","Cambio rápido","Cambio rapido","Snel wisselen","Gyorsváltás","Troca rápida","Szybka zmiana","Быстрая смена","Hızlı geçiş","クイック切り替え","빠른 전환","快速切换","快速切換","Troca rápida"],
  "Pause": ["Pause","Pause","Pausa","Pausa","Pauze","Szünet","Pausa","Pauza","Пауза","Duraklat","一時停止","일시 정지","暂停","暫停","Pausa"],
  "Gamut": ["Gamut","Farbraum","Gama de color","Gamma cromatica","Kleurbereik","Színtér","Gama de cores","Gama kolorów","Цветовой охват","Renk gamı","色域","색 영역","色域","色域","Gama de cores"],
  "Dynamic Tone Mapping": ["Mappage dynamique","Dynamisches Tone Mapping","Mapeo de tonos dinámico","Mappatura dinamica dei toni","Dynamische tonemapping","Dinamikus tónusleképezés","Mapeamento dinâmico de tons","Dynamiczne mapowanie tonów","Динамическая тональная компрессия","Dinamik ton eşleme","ダイナミックトーンマッピング","동적 톤 매핑","动态色调映射","動態色調對應","Mapeamento dinâmico de tons"],
  "Auto": ["Auto","Auto","Auto","Auto","Auto","Automatikus","Auto","Auto","Авто","Otomatik","自動","자동","自动","自動","Auto"],
  "episode": ["épisode","Folge","episodio","episodio","aflevering","epizód","episódio","odcinek","серия","bölüm","話","화","集","集","episódio"],
  "episodes": ["épisodes","Folgen","episodios","episodi","afleveringen","epizód","episódios","odcinków","серий","bölüm","話","화","集","集","episódios"],
};
const t = key => messages[key]?.[column] ?? key;

function episodeCount(n) {
  if (['ja', 'ko', 'zh'].includes(family)) return n + t('episode');
  if (family === 'ru' || family === 'pl') {
    const form = new Intl.PluralRules(family).select(n);
    if (form === 'few') return n + (family === 'ru' ? ' серии' : ' odcinki');
    return n + ' ' + t(form === 'one' ? 'episode' : 'episodes');
  }
  return n + ' ' + t(n === 1 ? 'episode' : 'episodes');
}

function icon(key) {
  if (key === 'omniphony')
    return '<svg data-icon="omniphony" aria-hidden="true" viewBox="0 0 48 48"><path d="M5 17V13L24 3 43 13V17M5 31V35L24 45 43 35V31M5 13 12 16.57M43 13 36 16.57M24 45V35" stroke-width="2.7"/><path d="M3 24H8C14 24 14 29.7 18.5 29.7C23 29.7 25 18.3 29.5 18.3C34 18.3 34 24 40 24H45" stroke-width="3"/></svg>';
  if (key === 'analyzer')
    return '<svg aria-hidden="true" viewBox="0 0 30 24"><path d="M3 9v6 M9 5v14 M15 2v20 M21 5v14 M27 9v6"/></svg>';
  return `<svg aria-hidden="true" data-icon="${key}" viewBox="0 0 24 24"><path d="${paths[key]}"/>${
    key.endsWith('10') ? '<text x="12" y="16">10</text>' : key==='screen' ? '<text x="12" y="13.5">LG</text>' : ''}</svg>`;
}
function button(action, key, label, caption = false, extra = '') {
  return `<button type="button" data-do="${action}" title="${safe(label)}" aria-label="${safe(label)}" ${extra}>${
    key ? icon(key) : ''}${caption || !key ? '<span>'+safe(label)+'</span>' : ''}</button>`;
}
const fmt = seconds => {
  const s = Math.max(0, Math.floor(seconds || 0));
  return (s >= 3600 ? Math.floor(s/3600)+':' : '') +
    [Math.floor(s/60)%60,s%60].map(n => String(n).padStart(2,'0')).join(':');
};
const main = $('main'), sheet = $('dialog'), body = $('dialog section');

let state = {}, player = {}, tv = {}, screen = '', trail = [];
let pairAddress = '';
let timer, messageTimer, active = true, updating = false, refreshingTV = false;
let progressTimer, sampledAt = 0, openingUntil = 0, queuedDelay;
let serviceReady = false, volumeTarget = '', titleKey, nextTV = 0;
const paired = () => tv.enabled && tv.paired;
const errors = {
  'stale-player': t('Playback changed'),
  'keyboard-unavailable': t('Open the Kodi keyboard first'),
  'passthrough': t('Volume controlled by the receiver'),
  'not-supported': t('Unavailable on this TV'),
  'picture-changed': t('TV settings changed. Refresh first.'),
  'not-confirmed': t('Change not confirmed by TV'),
  'forget-first': t('Forget the previous TV before pairing another one.'),
  'pair-refused': t('Pairing declined'),
  'tv-changed': t('Check the TV and pair again'),
  'mac-required': t('Enter the TV MAC address to wake it'),
  'tv-offline': t('TV unavailable'),
  'analyzer-unavailable': t('Analyzer unavailable'),
  'stale-settings':t('The default has changed. Check it and try again.'),
  'settings-error':t('Could not save the default.'),
  'invalid-request': t('Check the value'),
  'service-unavailable': t('Check the CB1 Remote service in Kodi')
};
function notify(message) {
  const feedback = $('#feedback');
  feedback.textContent = message;
  feedback.showPopover();
  clearTimeout(messageTimer);
  messageTimer = setTimeout(() => feedback.hidePopover(), 3200);
}
function report(error) {
  if (active || error.message !== 'unavailable')
    notify(errors[error.message] || t('Unable to complete the action'));
}
function reconnecting(waiting) {
  if (main.inert === waiting) return;
  main.inert = body.inert = waiting;
  $('#reconnect').hidden = !waiting;
  const message = t('Reconnecting to Kodi…');
  $('#reconnect span').textContent = waiting ? message : '';
  if (sheet.open) {
    const heading = $('#heading');
    if (waiting) {
      heading.dataset.title = heading.textContent;
      heading.textContent = message;
    } else if (heading.dataset.title) heading.textContent = heading.dataset.title;
  }
  if (waiting) release();
}
function unavailable(message) {
  active = false;
  clearTimeout(timer);
  clearTimeout(progressTimer);
  closeSheet();
  reconnecting(false);
  main.hidden = true;
  main.innerHTML = '';
  player = state = tv = {};
  pairAddress = '';
  displayedTV = undefined;
  serviceReady = false;
  volumeTarget = '';
  titleKey = undefined;
  query = '';
  results = [];
  $('#reconnect').hidden = false;
  $('#reconnect span').textContent = message;
}
let connecting;
async function post(payload, retry = true) {
  const response = await fetch('/cb1/remote/api', {
    method:'POST', credentials:'same-origin', cache:'no-store',
    headers:{'Content-Type':'application/json',Authorization:''},
    body:JSON.stringify(payload), signal:AbortSignal.timeout(6000)
  });
  if (response.status === 401 && retry) {
    if (document.documentElement.dataset.localStudio === 'true') {
      connecting ??= fetch('/cb1/login', {
        method:'POST', credentials:'same-origin', cache:'no-store',
        headers:{'Content-Type':'application/json',Authorization:''},
        body:JSON.stringify({local:true}), signal:AbortSignal.timeout(6000)
      }).finally(() => { connecting = null; });
      if ((await connecting).ok) return post(payload, false);
    }
    location.replace('/cb1/?remote=1');
    throw Error('login-required');
  }
  if ([401,403,404].includes(response.status)) {
    unavailable(response.status === 404
      ? t('Enable CB1 Studio & Remote in Kodi Settings.')
      : t('Connect to Kodi’s local network.'));
    throw Error('unavailable');
  }
  const data = await response.json();
  if (!response.ok || !data.ok) throw Error(data.reason || 'disconnected');
  return data;
}
// Rendering uses the signed-in Studio session only on its own endpoint.
async function studioAudio(payload) {
  const response = await fetch('/cb1/api', {
    method:'POST', credentials:'same-origin', cache:'no-store',
    headers:{'Content-Type':'application/json',Authorization:''},
    body:JSON.stringify(payload), signal:AbortSignal.timeout(6000)
  });
  if ([401,403].includes(response.status)) throw Error('login-required');
  const data = await response.json();
  if (!response.ok || !data.ok) throw Error(data.reason || 'disconnected');
  return data;
}
// Kodi accepts one GUI request at a time, including the periodic player read.
let ownerTail = Promise.resolve();
function api(op, args = {}) {
  if (op === 'playback') nextFullState = 0;
  const request = {version:1,op,...args};
  if (op === 'remoteService') return post(request);
  const next = ownerTail.then(() => {
    if (op === 'remoteState' && document.hidden) return;
    if (!active || (main.inert && op !== 'remoteState')) throw Error('disconnected');
    if (op === 'omniStatus' || op === 'omniSet') return studioAudio(request);
    return post(request);
  });
  ownerTail = next.catch(() => {});
  return next;
}
const service = (command, args) => api('remoteService',{command,...args});
const native = (action, value) => api('remoteAction',{serial:player.serial,action,value});
const playback = (action, value) => api('playback',{serial:player.serial,action,value});

const labels = {
  back:t('Back'), home:t('Home'), tracks:t('Tracks'),
  pad:t('Remote control'), keyboard:t('Keyboard'),
  queue:t('Queue'), library:t('Kodi library'), chapters:t('Chapters'),
  settings:t('Settings'), tv:t('LG TV'), fine:t('Fine adjustments'),
  spaces:'CB1 Remote', audio:t('Audio'), subs:t('Subtitles'), info:t('Player Info'),
  render:t('Rendering'), movieAudio:t('Rendering for this movie'),
  quick:t('Quick Switch'), analyzer:t('Signal Analyzer'), omniphony:'Omniphony', close:t('Close')
};
const hasRenderer = () => state.omniphony && !!player.audio?.length;
const tools = () => player.music ? `<div class="tools">${button('quick','quick',labels.quick)}
  ${hasRenderer()?button('musicRender','omniphony','Omniphony'):''}</div>` : `<div class="tools">${button('info','infoTV',labels.info)}${
  button('quick','quick',labels.quick)}${button('analyzer','analyzer',labels.analyzer)}${button('omniphony','omniphony',labels.omniphony)}</div>`;
const wheel = () => `<div class="wheel" role="group" aria-label="Kodi">
  ${['up','right','down','left'].map((key,i) => button(key,key,t(
    ['Up','Right','Down','Left'][i]))).join('')}
  ${button('ok','','OK')}</div>`;
const transport = () => `<div class="transport">
  ${button('minus10','back10','−10 s')}${button('stop','stop',t('Stop'))}
  ${button('toggle','pause',t('Pause'))}${button('plus10','fwd10','+10 s')}</div>`;
const navigation = (context = true) => button('back','back',labels.back,true)+
  button('home','home',labels.home,true)+(context ? button('context','more',t('Menu'),true) : '');
const volumeBar = () => `<div class="volume">
  ${button('mute','volume',t('Mute'))}
  ${button('downVol','less','−')}<input type="range" min="0" max="100" aria-label="${t('Volume')}">
  ${button('upVol','add','+')}<output></output>
  ${button('speaker','','Kodi')}</div>`;
const libraryKey = () => button('library','library',t('Library'),true);
function render() {
  main.innerHTML = `<header>
    <button class="brand" data-do="spaces"><span>CB1</span> Remote ${icon('chev')}</button>
    ${button('keyboard','kbd',labels.keyboard)}${button('settings','settings',labels.settings)}
    ${button('power','power',labels.tv,false,'hidden')}</header>
    <article class="${player.music?'movie music':player.playing ? 'movie' : 'idle'}">
    ${player.playing ? `<div class="art"><div>${icon(player.music?'music':'film')}</div></div>
      <div class="title"><h1></h1>${tools()}</div>
      <div class="timeline"><div class="line"><input type="range" min="0" step="1" aria-label="${t('Seek')}"><div></div></div>
      <div class="times"><time></time><div>${button('previous','prev',t(player.music?'Previous track':'Previous chapter'))}
        ${button('chapters','','1')}${button('next','next',t(player.music?'Next track':'Next chapter'))}</div><time></time></div></div>
      ${transport()}` : `<div class="idle-title"><h1>${t('Kodi home')}</h1><p>${t('Nothing playing')}</p></div>${wheel()}`}
    </article>
    ${volumeBar()}
    <nav>${libraryKey()}${player.playing ? button('pad','remote',labels.pad,true)+
      button('tracks','dialogue',labels.tracks,true) : navigation(false)}
    ${button('tv','screen',labels.tv,true,'hidden')}</nav>`;
  if (player.playing) {
    $('.title h1').textContent = player.title || 'Kodi';
    const marks = $('.line div');
    for (const chapter of player.chapters || []) {
      if (!player.duration || chapter.time <= 0 || chapter.time >= player.duration) continue;
      const mark = document.createElement('i');
      mark.style.left = (chapter.time/player.duration*100)+'%';
      marks.append(mark);
    }
  }
  main.hidden = false;
}
// Only estimate the on-screen clock between Kodi samples. Commands still use the player serial.
function position() {
  if (!player.playing || player.paused || !player.duration) return player.time;
  return Math.min(player.duration, player.time + (performance.now()-sampledAt)/1000);
}
const chapterIndex = (time = position()) => (player.chapters || []).findLastIndex(c => c.time <= time+.05);
function fill(el) {
  el.style.setProperty('--level', ((+el.value-el.min)/(el.max-el.min)*100)+'%');
}
function source() {
  if (paired() && (state.passthrough || volumeTarget !== 'kodi')) return 'tv';
  return 'kodi';
}
function updateVolume() {
  const lg = source() === 'tv', data = lg ? tv : state;
  const blocked = lg ? !tv.online || !Number.isFinite(tv.volume) : state.passthrough;
  each('.volume', bar => {
    const range = bar.querySelector('input'), target = bar.querySelector('[data-do=speaker]');
    if (range.dataset.busy) return;
    if (blocked) {
      target.textContent = lg ? t('LG TV unavailable') : 'Passthrough';
    } else {
      target.textContent = lg ? labels.tv : 'Kodi';
      range.value = Math.round(data.volume);
      fill(range);
      bar.querySelector('output').textContent = range.value;
    }
    target.disabled = !paired() || state.passthrough;
    target.hidden = !paired() && !blocked;
    bar.classList.toggle('blocked',!!blocked);
    for (const item of bar.querySelectorAll('button:not([data-do=speaker]),input')) item.disabled = !!blocked;
    const mute = bar.querySelector('[data-do=mute]');
    mute.disabled ||= typeof data.muted !== 'boolean';
    const key = data.muted || blocked ? 'mute' : 'volume';
    if (mute.firstElementChild.dataset.icon !== key) mute.innerHTML = icon(key);
    mute.setAttribute('aria-pressed',!!data.muted);
  });
}
function refresh() {
  each('main [data-do=tv],main [data-do=power]', b => b.hidden = !paired());
  const power = $('main [data-do=power]');
  if (!power) return;
  power.setAttribute('aria-pressed',!!tv.online);
  power.disabled = busyTV;
  updateVolume();
  refreshProgress();
  if (!player.playing) return;
  each('[data-do=toggle]', b => {
    b.disabled = !player.canPause;
    const label = player.paused ? t('Play') : t('Pause');
    if (b.title !== label) {
      b.title = label;
      b.setAttribute('aria-label',label);
      b.innerHTML = icon(player.paused ? 'play' : 'pause');
    }
  });
  each('[data-do=minus10],[data-do=plus10]', b => b.disabled = !player.canSeek);
  each('.tools [data-do=analyzer]', b => {b.disabled=state.analyzer===false;});
  each('.tools [data-do=omniphony]', b => {b.hidden=!state.omniphony;});
  each('.tools button', b => b.setAttribute('aria-pressed',state.overlay === b.dataset.do || (state.overlay === 'compact' && b.dataset.do === 'analyzer')));
}
function refreshProgress() {
  clearTimeout(progressTimer);
  if (!player.playing || !active || document.hidden || main.inert) return;
  const time = position();
  const seek = $('.timeline input');
  if (!seek.dataset.busy) {
    seek.disabled = !player.canSeek || !player.duration;
    seek.max = Math.ceil(player.duration);
    seek.value = time;
    fill(seek);
    $('.times time').textContent = fmt(time).padStart(8,'00:');
  }
  $('.times time:last-child').textContent = '−'+fmt(player.duration-time).padStart(8,'00:');
  const i = chapterIndex(time);
  $('.times div').hidden = player.music ? !player.total : (!player.chapters?.length || !player.canSeek);
  const jump = $('[data-do=chapters]');
  jump.textContent = player.music ? (player.total?t('Queue')+' · '+(player.position+1)+' / '+player.total:t('Queue')) : t('Chapter ')+ Math.max(i+1,1)+' / '+(player.chapters?.length||0);
  jump.setAttribute('aria-label',jump.textContent);
  jump.title = player.chapters?.[i]?.name || jump.textContent;
  $('[data-do=previous]').disabled = player.music ? !player.total : i <= 0;
  $('[data-do=next]').disabled = player.music ? !player.total : i >= (player.chapters?.length || 0)-1;
  if (!player.paused && time < player.duration)
    progressTimer = setTimeout(refreshProgress,1000);
}

let searchTimer, searchId = 0, kind = 'movie', results = [], query = '';
function closeSheet() {
  trail = [];
  shelf.length = 0;
  selected = null;
  recent = [];
  query = '';
  screen = '';
  searchId++;
  clearTimeout(searchTimer);
  if (sheet.open) sheet.close();
  body.replaceChildren();
}
function goBack() {
  if (shelf.length) return previousShelf();
  if (trail.length) openSheet(trail.pop(), false);
  else closeSheet();
}
function openSheet(name, push = true) {
  if (push && screen && screen !== name) trail.push(screen);
  screen = name;
  sheet.className = name;
  $('dialog header').innerHTML = (trail.length ? button('return','left',labels.back) : '')+
    '<h2 id="heading">'+labels[name]+'</h2>'+button('close','close',labels.close);
  showBody();
  if (!sheet.open) sheet.showModal();
  if (name === 'keyboard' && state.keyboard) $('#sendText').focus();
  if (name === 'keyboard' || name === 'tracks') schedule(0);
  if (name === 'settings' && $('#devices')) discoverTVs();
}
let trackTab = 'audio';
function tracks() {
  const keys = player.music?[]:['audio','subs'];
  if (hasRenderer()) keys.push('render');
  else if (trackTab === 'render') trackTab = player.audio.length ? 'audio' : 'subs';
  if(player.music && !hasRenderer())return '<p>'+t('Kodi is handling audio')+'</p>';
  const tabs = keys.map(key => button('tracksTab-'+key,'',labels[key],false,
    'aria-pressed="'+(trackTab === key)+'"')).join('');
  return '<div class="segments">'+tabs+'</div>'+keys.map(key => {
    const hidden = key === trackTab ? '' : 'hidden';
    if (key === 'render') return `<div data-track="render" ${hidden}>…</div>`;
    const audio = key === 'audio', items = audio ? player.audio : player.subtitles;
    return `<div data-track="${key}" ${hidden}>${
      audio ? (hasRenderer() ? button('movieAudio','adjust',labels.movieAudio,true) : '') : row('subOff',language === 'fr' ? 'Désactivés' : t('Off'))}
      ${items.map(item => row(key+'-'+item.index,item.name,[item.language,item.codec,
        item.channels && item.channels+' ch',item.forced && t('Forced'),item.sdh && 'SDH'].filter(Boolean).join(' · '))).join('')}
      ${items.length ? `<div class="row">${t('Delay')}${button(key+'Earlier','less','−')}
        <output data-delay="${key}"></output>${button(key+'Later','add','+')}</div>
        ${button(key+'Reset','',t('Reset delay'))}` : ''}</div>`;
  }).join('');
}
function syncTracks() {
  const audio = 'audio-'+player.currentAudio;
  const subs = player.subtitleEnabled && player.currentSubtitle >= 0 ? 'subs-'+player.currentSubtitle : 'subOff';
  each('.tracks button.row', button => {
    const selected = button.dataset.do === audio || button.dataset.do === subs;
    if (button.getAttribute('aria-pressed') === String(selected)) return;
    button.setAttribute('aria-pressed',selected);
    button.querySelector('path').setAttribute('d',paths[selected ? 'tick' : 'right']);
  });
  each('.tracks output[data-delay]', output => {
    const delay = output.dataset.delay === 'audio' ? player.audioDelay : player.subtitleDelay;
    const text = Math.round(delay*1000)+' ms';
    if (output.textContent !== text) output.textContent = text;
  });
}
const renderers = ['Kodi',t('Omniphony · Speakers'),t('Omniphony · Headphones'),'Omniphony Monitor'];
function rendererControls(info) {
  const {active,requested,busy,switchable,output} = info;
  const waiting = t('Waiting for audio');
  if (info.serial !== player.serial || !info.input) return '<p>'+waiting+'</p>';
  const locked = busy || !switchable;
  const passthrough = (active === 0 || active === 3) && state.passthrough;
  const formats = [passthrough ? 'Passthrough' : 'PCM / Passthrough',
    ({6:'PCM 5.1',8:'PCM 7.1'})[info.roomChannels] || 'PCM', 'PCM 2.0',t('Visualisation and analysis only')];
  const choices = [0,3,2,1].map(mode => `<button data-do="renderer-${mode}" aria-pressed="${active === mode}"
    ${locked ? 'disabled' : ''}><span>${renderers[mode]}</span><small>${
      safe(mode !== 3 && mode === active && output && !state.passthrough ? output : formats[mode])}</small></button>`).join('');
  const note = busy ? waiting : info.reason ? t('Omniphony unavailable · Kodi is handling audio') :
    !switchable ? t('This playback cannot switch audio renderer.') : '';
  const row = (label,value) => `<div class="render-line"><span>${label}</span><b>${safe(value)}</b></div>`;
  const correction = active === 1 ? row(t('Room correction'),
    info.room ? t('Active') : t('Inactive')) : '';
  const actions = active === info.default || busy || active !== requested ?
    row(t('Default choice'),renderers[info.default]) :
    button('renderer-save','save',t('Use as default'),true)+
    (switchable ? button('renderer-reset','',t('Return to ')+renderers[info.default]) : '');
  const device = active === 1 && info.roomDevice;
  const signal = [device,passthrough && 'Passthrough',output].filter(Boolean).join(' · ');
  const source = [info.input,info.sourceBits>0 && info.sourceBits+'-bit',info.sourceRate && (info.sourceRate/1000)+' kHz'].filter(Boolean).join(' · ');
  return row(t(info.music?'Music':'Only for this movie'),info.music?source:info.input)+choices+
    (note ? '<p role="status">'+note+'</p>' : '')+correction+
    row(t('Output'),[signal,info.music&&info.sinkRate&&(info.sinkRate/1000)+' kHz'].filter(Boolean).join(' · ') || '—')+'<div class="render-actions">'+actions+'</div>';
}

async function syncRenderer(action) {
  const panel = $('[data-track=render]');
  if (!panel || panel.hidden || panel.inert || document.hidden) return;
  if (!action && panel.denied) return;
  const write = action && action !== 'retry';
  if (!write && panel.reading) return;
  let args;
  if (write) {
    const info = panel.info;
    if (!info || info.serial !== player.serial) return;
    args = action === 'save' ? {scope:info.music?'musicDefault':'default',expected:info.default,mode:info.active} :
      {scope:info.music?'music':'movie',serial:info.serial,mode:action === 'reset' ? info.default : +action};
    panel.inert = true;
  } else panel.reading = true;
  try {
    const info = await api(write ? 'omniSet' : 'omniStatus',args);
    if (!panel.isConnected || panel.hidden || (!write && panel.inert)) return;
    panel.info = info;
    panel.denied = false;
    const html = rendererControls(info);
    if (html !== panel.markup) {
      panel.innerHTML = html;
      panel.markup = html;
    }
  } catch (error) {
    if (!panel.isConnected || panel.hidden || (!write && panel.inert)) return;
    panel.info = panel.markup = null;
    panel.denied = error.message === 'login-required';
    panel.innerHTML = (panel.denied ?
      `<a href="/cb1/">${t('Sign in to CB1 Studio')}${icon('right')}</a>` :
      '<p>'+t('Audio rendering unavailable')+'</p>')+
      button('renderer-retry','refresh',t('Refresh'),true);
    if (write && !panel.denied) report(error);
  } finally {
    if (write) {
      panel.inert = false;
      schedule(120);
    } else panel.reading = false;
  }
}
function libraryCover(src,music=false) {
  const valid = typeof src === 'string' && /^data:image\/jpeg;base64,[a-zA-Z0-9+/]+=*$/.test(src);
  return '<span class="library-cover'+(music?' music-cover':'')+'" aria-hidden="true">'+
    (valid ? '<img alt="" decoding="async" src="'+src+'">' : icon(music?'music':'film'))+'</span>';
}
function row(action, title, detail = '', selected = false, cover = '') {
  return `<button class="row" data-do="${action}">${cover}<span>${safe(title)}
    ${detail ? '<small>'+safe(detail)+'</small>' : ''}</span>${icon(selected ? 'tick' : 'right')}</button>`;
}
function showBody() {
  switch (screen) {
    case 'spaces':
      body.innerHTML = `<button class="row" data-do="close">${icon('remote')}CB1 Remote</button>
        <a class="row" href="/cb1/">${icon('adjust')}CB1 Studio ${icon('right')}</a>`;
      break;
    case 'keyboard':
      body.innerHTML = `<form id="typing"><label for="sendText">${t('Type in Kodi')}</label><input maxlength="256" type="text" id="sendText" required
        autocomplete="off" placeholder="${t('Type in Kodi')}">
        <button class="primary">${t('Send to Kodi')}</button></form>
        <p id="keyboardNote">${errors['keyboard-unavailable']}</p>`;
      break;
    case 'pad':
      body.innerHTML = tools()+wheel()+'<div class="nav-tools">'+libraryKey()+navigation()+'</div>'+transport()+volumeBar();
      break;
    case 'queue':
      body.innerHTML='<div class="segments">'+
        button('shuffle','',t('Shuffle'),false,'aria-pressed="'+player.shuffled+'"')+
        button('repeat','',t('Repeat')+' · '+[t('Off'),'1',t('All')][player.repeat],false,'aria-pressed="'+!!player.repeat+'"')+'</div>'+
        (player.queue||[]).map(item=>row('song-'+item.index,item.label,String(item.index+1),item.index===player.position)).join('');
      break;
    case 'chapters':
      body.innerHTML = player.chapters.map((c,i) => row('ch-'+i,
        c.name || t('Chapter ')+(i+1), fmt(c.time), i === chapterIndex())).join('');
      break;
    case 'library':
      body.innerHTML = `<label class="search">${icon('search')}<input id="query" type="search" maxlength="120"
        value="${safe(query)}" aria-label="${t('Search your library')}"
        placeholder="${t('Search')}"></label>
        <div id="recent"></div>
        <div class="segments">${button('movie','',t('Movies'))}
          ${button('tvshow','',t('TV shows'))}
          ${button('episode','',t('Episodes'))}${button('music','',t('Music'))}</div>
        <div id="musicCategories" class="segments" hidden>${['artist','album','song','genre','recent','playlist'].map((key,i)=>
          button(key,'',t(['Artists','Albums','Songs','Genres','Recent','Playlists'][i]))).join('')}</div><div id="results"></div>`;
      search();
      loadRecent($('#recent'));
      break;
    case 'tracks': body.innerHTML = tracks(); syncTracks(); break;
    case 'settings': body.innerHTML = settings(); break;
    case 'tv': case 'fine': body.innerHTML = picture(screen === 'fine'); break;
  }
  body.scrollTop = 0;
  each('dialog input[type=range]',fill);
  refresh();
  enableKeyboard();
}
function enableKeyboard() {
  if (screen !== 'keyboard') return;
  $('#keyboardNote').hidden = state.keyboard;
  $('#typing button').disabled = !state.keyboard;
}
function rerender() {
  if (!screen) return;
  const scroll = body.scrollTop;
  showBody();
  body.scrollTop = scroll;
}
const shelf = [];
let recent = [], selected;
function progress(item) {
  if (!item.resume || !(item.duration > item.resume)) return '';
  return '<progress value="'+Number(item.resume)+'" max="'+Number(item.duration)+'"></progress>';
}
function episodeNo(item) {
  return item.kind === 'episode' ? 'S'+item.season+' · E'+item.episode : '';
}
function detail(item) {
  if (item.music) return [item.artist,item.album,item.duration&&fmt(item.duration)].filter(Boolean).join(' · ');
  if (item.kind === 'season' || item.kind === 'tvshow')
    return [item.year, item.episode && episodeCount(item.episode)].filter(Boolean).join(' · ');
  return [episodeNo(item) && item.show,episodeNo(item),item.year,item.duration && fmt(item.duration),
    item.resume && t('Resume at ')+fmt(item.resume)].filter(Boolean).join(' · ');
}
async function loadRecent(target) {
  try {
    const data = await service('library',{kind:'continue'});
    if (!target.isConnected || !data.items.length) return;
    recent = data.items;
    target.innerHTML = '<h3>'+t('Continue watching')+'</h3><div class="recent-strip">'+
      recent.map((item,i) => '<button data-do="recent-'+i+'">'+libraryCover(item.cover)+
        '<span><strong>'+safe(item.show || item.title)+'</strong><small>'+
        safe([episodeNo(item),fmt(item.resume)].filter(Boolean).join(' · '))+'</small>'+
        progress(item)+'</span></button>').join('')+'</div>';
  } catch {
    // Browsing is still available when Kodi has no playback history.
  }
}
function search(delay = 0) {
  const id = ++searchId;
  clearTimeout(searchTimer);
  const music=['artist','album','genre','song','recent','playlist'].includes(kind);
  $('#musicCategories').hidden=!music;
  each('.segments button', b => b.setAttribute('aria-pressed', b.dataset.do === kind || (music&&b.dataset.do==='music')));
  results = [];
  $('#recent').hidden = music||!!query.trim();
  body.scrollTop = 0;
  $('#results').textContent = '…';
  searchTimer = setTimeout(() => loadItems(id),delay);
}
async function loadItems(id) {
  const target = $('#results');
  if (screen !== 'library' || searchId !== id || !target) return;
  const start = results.length;
  const parent = shelf.at(-1)?.item;
  const filter = !parent ? {kind,query:query.trim()} : parent.music ?
    {kind:parent.kind==='artist'?'album':'song',parent:parent.kind,item:parent.item} : parent.kind === 'tvshow'
    ? {kind:'season',showId:parent.item}
    : {kind:'episode',showId:parent.showId,season:parent.season};
  try {
    const data = await service('library',{...filter,start});
    if (screen !== 'library' || searchId !== id || !target.isConnected) return;
    if (!start) target.replaceChildren();
    target.querySelector('[data-do=more]')?.remove();
    const entries = data.items.map((item,i) => {
      const title = item.kind === 'season' ? seasonName(item) : item.title;
      return row('item-'+(i+start),title,detail(item),item.watched,libraryCover(item.cover || parent?.cover,item.music));
    });
    results.push(...data.items);
    if (!results.length) target.textContent = t('No results');
    if (data.items.length && data.total > results.length) entries.push(button('more','',t('More')));
    target.insertAdjacentHTML('beforeend',entries.join(''));
  } catch (error) {
    if (id !== searchId || !target.isConnected) return;
    const message = errors[error.message] || t('Library unavailable');
    if (start) notify(message);
    else {
      target.textContent = message;
      target.insertAdjacentHTML('beforeend',button('more','',t('Retry')));
    }
  }
}
function seasonName(item) {
  if (item.title && !/^Season [0-9]+$|^Specials$/.test(item.title)) return item.title;
  if (item.season === 0) return t('Specials');
  if (family === 'zh') return '第' + item.season + '季';
  if (family === 'hu') return item.season + '. évad';
  return t('Season ')+item.season;
}
function previousShelf() {
  const previous = shelf.pop();
  searchId++;
  selected = shelf.at(-1)?.item || null;
  screen = 'library';
  results = previous.results;
  $('dialog header').replaceChildren(...previous.header);
  body.replaceChildren(...previous.nodes);
  body.scrollTop = previous.scroll;
  previous.focus?.focus({preventScroll:true});
  if (!results.length && $('#results')?.textContent === '…') loadItems(searchId);
  if ($('#recent') && !recent.length) loadRecent($('#recent'));
}
async function selectItem(item) {
  if (!item || screen !== 'library') return;
  const header = $('dialog header'), id = ++searchId;
  clearTimeout(searchTimer);
  shelf.push({item,results,scroll:body.scrollTop,focus:document.activeElement,
    header:[...header.childNodes],nodes:[...body.childNodes]});
  results = [];
  selected = item;
  const series = item.kind === 'tvshow', season = item.kind === 'season';
  const playable = item.music ? item.kind==='song' : !series && !season;
  screen = playable ? 'item' : 'library';
  const title = season ? seasonName(item) : item.title;
  header.innerHTML = button('return','left',labels.back)+'<h2 id="heading">'+
    safe(item.music?t('Music'):(episodeNo(item) || season) ? item.show : series ? t('TV shows') : t('Movie'))+
    '</h2>'+button('close','close',labels.close);
  const art = item.cover || shelf.at(-2)?.item.cover;
  body.innerHTML = '<div class="feature">'+libraryCover(art,item.music)+'<div><h2>'+safe(title)+'</h2>'+
    '<small>'+safe(detail({...item,show:'',resume:0}))+'</small><small class="genres"></small>'+
    progress(item)+'</div></div><p class="synopsis"></p>'+
    (playable ? (player.playing ? '<small>'+t('Replaces ')+safe(player.title)+'</small>' : '')+
      '<div class="play-choices">'+
      (item.resume ? button('resume','play',t('Resume at ')+fmt(item.resume),true) : '')+
      button('open',item.resume ? 'refresh' : 'play',item.resume ? t('Start over') : t('Play'),true)+'</div>'
      : (item.music&&['album','playlist'].includes(item.kind)?'<div class="play-choices">'+button('open','play',t('Play'),true)+'</div>':'')+
        '<h3>'+(item.music?t(item.kind==='artist'?'Albums':'Songs'):series ? t('Seasons') : t('Episodes'))+'</h3><div id="results">…</div>');
  body.scrollTop = 0;
  if (!playable) loadItems(id);
  if(item.music&&playable&&!(item.item>0))body.querySelector('.play-choices button').disabled=true;
  if (season||item.music) return;
  const genres = $('.genres'), synopsis = $('.synopsis'), poster = $('.feature .library-cover');
  try {
    const data = await service('library',{kind:item.kind,item:item.item});
    genres.textContent = [data.genre, data.rating > 0 && '★ '+Number(data.rating).toFixed(1)].filter(Boolean).join(' · ');
    if (data.cover) poster.outerHTML = libraryCover(data.cover);
    const plot = data.plot || '';
    if (plot.length > 260) {
      const first = plot.slice(0,240).replace(/\s+\S*$/, '');
      synopsis.innerHTML = safe(first)+'… <button type="button">' + t('More') + '</button>';
      synopsis.querySelector('button').onclick = () => { synopsis.textContent = plot; };
    } else synopsis.textContent = plot;
  } catch (error) {
    if (id === searchId) notify(errors[error.message] || t('Details unavailable'));
  }
}
const option = (v, label, active) => `<option value="${safe(v)}"${active ? ' selected' : ''}>${safe(label)}</option>`;
const toggle = (name, label) => `<label class="row">${label}<input type="checkbox" data-config="${name}"
    role="switch" ${tv[name] ? 'checked' : ''}></label>`;
async function discoverTVs() {
  const devices = $('#devices');
  const scan = $('[data-do=discover]');
  if (!devices || scan.disabled) return;
  scan.disabled = true;
  devices.textContent = t('Searching the local network…');
  try {
    const {devices: addresses} = await service('discover');
    if (!devices.isConnected) return;
    devices.innerHTML = addresses.map(ip => row('pair-'+ip, 'LG webOS', ip)).join('') ||
      t('No TV found. Check that it’s on and connected to the same network.');
  } catch {
    devices.textContent = t('Search unavailable. Enter the TV’s IP address.');
  } finally {
    scan.disabled = false;
  }
}
async function pairTV(address) {
  if (busyTV) return;
  const field = $('#address');
  field.value = address;
  const octets = address.split('.');
  const valid = octets.length === 4 && octets.every(n => /^(0|[1-9][0-9]{0,2})$/.test(n) && +n <= 255);
  const local = octets[0] === '10' || (octets[0] === '192' && octets[1] === '168') ||
    (octets[0] === '172' && +octets[1] >= 16 && +octets[1] <= 31);
  field.setCustomValidity(valid && local ? '' :
    t('Enter the TV’s local IPv4 address.'));
  if (!field.reportValidity()) return;
  pairAddress = address;
  field.disabled = true;
  $('#pair button').disabled = true;
  return changeTV('pair', {value:address});
}
function remoteAppearance(data) {
    const selected = savedAppearance('theme');
    const chosen = selected === 'Slate' ? 'Vert' : selected;
    const palette = ['Vert','Ink','Altair','Frost','Boreal'].includes(chosen) ? chosen : (['Vert', 'Ink', 'Altair', 'Frost', 'Boreal'][data.palette] || 'Ink');
    const mediaBorders = savedAppearance('borders');
    const borders = ['0','1','2'].includes(mediaBorders) ? mediaBorders : String(data.windowBorders ?? 2);
    if (document.documentElement.dataset.windowBorders !== borders) document.documentElement.dataset.windowBorders = borders;
    if (document.documentElement.dataset.palette !== palette) {
      document.documentElement.dataset.palette = palette;
      $('meta[name="theme-color"]').content =
        getComputedStyle(document.documentElement).getPropertyValue('--bar').trim() || '#14171c';
    }
}
function savedAppearance(key) {
  try {return localStorage.getItem('cb1.remote.'+key)||'';} catch {return '';}
}
function appearanceField(key,label,values) {
  const active=savedAppearance(key);
  return '<label class="row">'+safe(t(label))+'<select data-look="'+key+'">'+
    [['','Follow Kodi'],...values].map(([value,name])=>option(value,t(name),value===active)).join('')+'</select></label>';
}
function settings() {
  let html = serviceReady ? toggle('enabled',t('Control an LG TV')) :
    row('checkService',t('Reconnect'),errors['service-unavailable']);
  if (tv.enabled) {
    if (tv.pending) {
      html += '<h3>'+safe(['LG webOS',pairAddress || tv.address].filter(Boolean).join(' · '))+'</h3>'+
        '<p>'+t('Accept the request on the TV.')+'</p>'+
        row('cancelPair',t('Cancel'));
    } else if (!paired() || tv.revoked) {
      html += `<div class="lg-search"><h3>LG webOS</h3>
        <button type="button" data-do="discover">${icon('refresh')}${t('Search')}</button></div>
        <div id="devices" role="status"></div>
        <label for="address">${t('TV IP address')}</label>
        <form id="pair"><input id="address" placeholder="192.168.1.20" required
          autocomplete="off" inputmode="decimal" value="${safe(pairAddress || tv.address)}">
          <button class="primary">${t('Pair')}</button></form>`;
    } else {
      const ports = tv.inputs?.length ? tv.inputs : ['HDMI_1','HDMI_2','HDMI_3','HDMI_4'];
      html += row('tv',tv.model || labels.tv,tv.address)+'<h3>HDMI · '+t('Power sync over IP')+'</h3>'+
        `<label class="row">${t('Kodi HDMI port')}<select data-config="port">${
          [...new Set([...ports,tv.port])].map(p => option(p,p.replace('_',' '),p === tv.port)).join('')}</select></label>
          <label class="row">${t('TV MAC address')}<input data-config="mac" maxlength="17"
            type="text" placeholder="AA:BB:CC:DD:EE:FF" value="${safe(tv.mac)}"></label>
          <p>${t('Wake requires Wake on LAN and the TV MAC address.')}</p>`+
        toggle('wake',t('Turn on with Kodi'))+
        toggle('source',t('Switch to Kodi on wake'))+
        toggle('sleep',t('Turn off with Kodi on its HDMI port'))+
        toggle('shortcut',t('Win + H · Wake TV and show Kodi'));
    }
    if (paired()) html += row('forget',t('Forget this TV'));
  }
  html+='<h3>'+safe(t('Only on this device'))+'</h3>'+
    appearanceField('theme','Theme',['Ink','Slate','Altair','Frost','Boreal'].map(k=>[k,k]))+
    appearanceField('borders','Window borders',[['0','No'],['2','Yes'],['1','Playback panels only']]);
  return html;
}
const controls = {
  backlight:t('OLED pixel brightness'), contrast:t('Contrast'),
  brightness:t('Black level'), color:t('Colour depth'),
  tint:t('Tint'), sharpness:t('Sharpness'), pictureMode:t('Picture mode'),
  truMotionJudder:'TruMotion · De-Judder',truMotionBlur:'TruMotion · De-Blur',
  colorTemperature:t('Colour temperature'),colorGamut:t('Gamut'),
  peakBrightness:t('Peak brightness'),dynamicToneMapping:t('Dynamic Tone Mapping'),
  realCinema:'Real Cinema',noiseReduction:t('Noise reduction'),truMotionMode:'TruMotion'
};
const pictureLabels = {
  dolbyHdrCinema:t('Dolby Vision Cinema'),
  dolbyHdrCinemaBright:t('Dolby Vision Cinema Home'),
  dolbyHdrStandard:'Dolby Vision Standard',
  on:t('On'),off:t('Off'),auto:t('Auto'),
  high:t('High'),medium:t('Medium'),low:t('Low'),
  wide:t('Wide'),native:t('Native')
};
// Bind edits to the mode and value shown when the panel opened.
let displayedTV;
function picture(fine) {
  displayedTV = tv;
  if (!paired()) return row('settings',labels.settings);
  let html = '<p>'+safe(tv.model || labels.tv)+' · '+safe(tv.input?.replace('_',' ') ||
    (tv.online ? tv.mode || t('Connected') : t('Offline')))+'</p>';
  html += row('input',t('Switch TV to Kodi'),tv.port.replace('_',' '));
  if (tv.online) {
    const keys = Object.keys(controls).filter(k => tv.picture[k]);
    const quick = ['pictureMode','backlight','contrast'];
    if (tv.inputs.length) html += `<label class="row">HDMI<select id="hdmi">${option('', '—', !tv.input)}
      ${tv.inputs.map(p => option(p,p.replace('_',' '),tv.input === p)).join('')}</select></label>`;
    for (const key of (fine ? keys : quick)) {
      const c = tv.picture[key];
      if (!c) continue;
      const field = c.options ? `<select data-control="${key}">${c.options.map(v =>
        option(v,pictureLabels[v] || v.replace(/([a-z])([A-Z])/g,'$1 $2'),v === c.value)).join('')}</select>` :
        `<input type="range" min="${c.min}" max="${c.max}" value="${c.value}" data-control="${key}"><output>${c.value}</output>`;
      html += c.options ? `<label class="row picture">${controls[key]}${field}</label>` :
        `<div class="row picture"><label for="picture-${key}">${controls[key]}</label>${
          button('pictureStep-'+key+'-down','less','− '+controls[key])}${
          field.replace('<input ', '<input id="picture-'+key+'" ')}${
          button('pictureStep-'+key+'-up','add','+ '+controls[key])}</div>`;
    }
    if (!fine && keys.some(k => !quick.includes(k))) html += row('fine',labels.fine);
    if (!keys.length) html += '<p>'+t('Picture controls unavailable in this mode')+'</p>';
    if (tv.undo) html += row('undo',t('Undo last adjustment'));
  }
  return html + row('status',t('Refresh'));
}

let busyTV = false, configRevision = 0;
async function syncTV() {
  if (!active || document.hidden || refreshingTV || busyTV) return;
  const revision = configRevision, pending = tv.pending, online = tv.online;
  const wasReady = serviceReady, wasRevoked = tv.revoked, wasPaired = paired();
  refreshingTV = true;
  try {
    let data = await service(paired() || pending ? 'status' : 'config');
    if (!active || document.hidden || revision !== configRevision) return;
    serviceReady = true;
    if (data.enabled && data.paired && !data.pending && (!paired() || pending)) {
      tv = data;
      data = await service('status');
      if (!active || document.hidden || revision !== configRevision) return;
    }
    tv = data;
    if (tv.pending) nextTV = Date.now()+900;
    else if (paired()) nextTV = Date.now()+5000;
  } catch (error) {
    if (revision !== configRevision) return;
    tv.online = false;
    if (!wasReady && screen === 'settings') report(error);
    if (pending) {
      tv.pending = false;
      report(error);
    }
  } finally {
    refreshingTV = false;
  }
  if (!active || revision !== configRevision) return;
  if (paired() && !tv.pending && !tv.revoked) pairAddress = '';
  if (screen === 'settings' && (wasReady !== serviceReady || pending !== tv.pending ||
      wasPaired !== paired() || wasRevoked !== tv.revoked)) {
    rerender();
    if ((!wasReady || wasRevoked !== tv.revoked) && $('#devices')) discoverTVs();
  }
  if (['tv','fine'].includes(screen) && online !== tv.online) rerender();
  refresh();
}
async function changeTV(command, args) {
  if (busyTV) return;
  busyTV = true;
  configRevision++;
  refresh();
  const previous = tv;
  try {
    if (command === 'standby') await native('standby');
    const data = await service(command,args);
    if (!active) return;
    tv = command === 'configure' && data.enabled ? {...previous,...data,online:previous.online} : data;
    serviceReady = true;
    if (command === 'wake' || command === 'input') {
      await native('wake');
      notify(t('Wake requested'));
    }
    if (command === 'forget' || !tv.enabled) {
      volumeTarget = '';
      pairAddress = '';
    }
    nextTV = Date.now()+1000;
    if (tv.pending) schedule(1000);
    if (command === 'configure' && data.enabled && data.paired && !previous.enabled) nextTV = 0;
  } catch (error) {
    if (['picture-changed','not-confirmed'].includes(error.message)) {
      tv = await service('status').catch(() => ({...previous,online:false}));
    }
    throw error;
  } finally {
    busyTV = false;
    if (['tv','fine','settings'].includes(screen)) rerender();
    if (command === 'configure' && !previous.enabled && tv.enabled && $('#devices')) discoverTVs();
    refresh();
  }
}
async function volume(name,value,output = source()) {
  if (output !== source()) return;
  if (output === 'tv') return changeTV(name,{value});
  await native(name,value);
  state[name === 'mute' ? 'muted' : 'volume'] = value;
  refresh();
}
async function action(key) {
  if (!active) return;
  const [type,index] = key.split('-');
  if (type === 'return') return goBack();
  if (type === 'close') return closeSheet();
  if (player.music && (key==='musicRender'||key==='tracks')) {
    trackTab='render';
    return openSheet('tracks');
  }
  if (player.music && key==='chapters') return openSheet('queue');
  if (player.music && ['previous','next','shuffle','repeat','song'].includes(type)) {
    if(type==='song') closeSheet();
    await native(type,type==='song'?Number(index):type==='shuffle'?!player.shuffled:
      type==='repeat'?(player.repeat+1)%3:undefined);
    nextFullState=0;
    schedule(120);
    return;
  }
  if (['keyboard','spaces','settings','tv','fine','pad','library','tracks','chapters'].includes(key)) {
    if (key === 'tracks') trackTab = player.audio.length ? 'audio' : 'subs';
    if (key === 'settings' && !serviceReady) await syncTV();
    return openSheet(key);
  }
  if (key === 'checkService') return syncTV();
  if (key === 'discover') return discoverTVs();
  if (type === 'pair') return pairTV(index);
  if (['undo','input','forget','cancelPair','status'].includes(key)) return changeTV(key);
  if (key === 'power') return changeTV(tv.online ? 'standby' : 'wake');
  if (key === 'speaker') {
    volumeTarget = source() === 'tv' ? 'kodi' : 'tv';
    return updateVolume();
  }
  const vol = source() === 'tv' ? tv : state;
  if (key === 'mute') return volume('mute',!vol.muted);
  if (key === 'upVol' || key === 'downVol')
    return volume('volume',Math.max(0,Math.min(100,Math.round(vol.volume)+(key === 'upVol' ? 1 : -1))));
  if (key === 'movieAudio') return action('tracksTab-render');
  if (type === 'tracksTab') {
    trackTab = index;
    each('[data-track]',panel => {
      panel.hidden = panel.dataset.track !== index;
      if (panel.hidden && panel.dataset.track === 'render') {
        panel.info = panel.markup = null;
        panel.denied = false;
        panel.textContent = '…';
      }
    });
    each('.tracks .segments button',b => b.setAttribute('aria-pressed',String(b.dataset.do === key)));
    body.scrollTop = 0;
    if (index === 'render') return syncRenderer();
    return;
  }
  if (type === 'renderer') return syncRenderer(index);
  if (type === 'pictureStep') {
    const input = $(`input[data-control="${index}"]`);
    if (!input || input.disabled) return;
    if (key.endsWith('-up')) input.stepUp(); else input.stepDown();
    input.dispatchEvent(new Event('input',{bubbles:true}));
    input.dispatchEvent(new Event('change',{bubbles:true}));
    return;
  }
  if (['movie','episode','tvshow','music','artist','album','song','genre','recent','playlist'].includes(key)) { kind = key==='music'?'artist':key; return search(); }
  if (key === 'more') {
    const more = $('[data-do=more]');
    more.disabled = true;
    try { await loadItems(searchId); } finally { more.disabled = false; }
    return;
  }
  if (type === 'item') return selectItem(results[index]);
  if (type === 'recent') return selectItem(recent[index]);
  if (type === 'open' || type === 'resume') {
    const choices = body.querySelectorAll('.play-choices button');
    if (!selected || (screen !== 'item'&&!selected.music) || !choices.length || choices[0].disabled) return;
    choices.forEach(b => b.disabled = true);
    try {
      await service('open',{kind:selected.kind,item:selected.item,resume:type === 'resume'});
      if (choices[0].isConnected) closeSheet();
      openingUntil = performance.now()+5000;
      schedule(120);
    } finally { choices.forEach(b => b.disabled = false); }
  } else if (['previous','next','ch'].includes(type)) {
    const target = type === 'ch' ? +index : chapterIndex()+(type === 'previous' ? -1 : 1);
    if (player.chapters[target]) await native('chapter',player.chapters[target].index);
    if (type === 'ch') closeSheet();
  } else if (key === 'toggle') await playback(player.paused ? 'play' : 'pause');
  else if (key === 'stop') await playback('stop');
  else if (key === 'plus10' || key === 'minus10') await playback('relative',key === 'plus10' ? 10 : -10);
  else if (type === 'audio' || type === 'subs') await playback(type === 'audio' ? 'audio' : 'subtitle',+index);
  else if (key === 'subOff') await playback('subtitleEnabled',false);
  else if (['info','analyzer','omniphony','quick'].includes(key) && state.omniphony) {
    const target = (state.overlay === key || (state.overlay === 'compact' && key === 'analyzer')) ? 'closed' : key;
    await native('overlay',target);
  } else await native(key);
  schedule(120);
}

let repeat, held = false;
function release() { clearTimeout(repeat); }
document.addEventListener('pointerdown', event => {
  release();
  held = false;
  const btn = event.target.closest('.wheel button');
  if (!btn || !event.isPrimary) return;
  btn.setPointerCapture(event.pointerId);
  const step = async () => {
    if (document.hidden || !btn.hasPointerCapture(event.pointerId) || !btn.isConnected) return;
    held = true;
    try {
      await native(btn.dataset.do === 'ok' ? 'context' : btn.dataset.do);
      if (!document.hidden && btn.dataset.do !== 'ok' && btn.hasPointerCapture(event.pointerId)) repeat = setTimeout(step,125);
    } catch (error) { report(error); }
  };
  repeat = setTimeout(step,btn.dataset.do === 'ok' ? 550 : 340);
});
for (const name of ['pointerup','pointercancel','lostpointercapture']) document.addEventListener(name,release);
document.addEventListener('click', event => {
  const b = event.target.closest('[data-do]');
  if (b && !b.disabled && !(held && event.detail && b.closest('.wheel'))) action(b.dataset.do).catch(report);
});
document.addEventListener('input', ({target:el}) => {
  if (el.id === 'address') el.setCustomValidity('');
  if (el.id === 'query') {
    query = el.value;
    return search(250);
  }
  if (el.type !== 'range') return;
  el.dataset.busy = '1';
  fill(el);
  if (el.closest('.timeline')) $('.times time').textContent = fmt(+el.value).padStart(8,'00:');
  else el.parentElement.querySelector('output').textContent = el.value;
  el.dataset.target ||= source();
});
async function change(el) {
  if (el.dataset.config) {
    const value = el.type === 'checkbox' ? el.checked : el.value.trim();
    return changeTV('configure',{name:el.dataset.config,value});
  }
  if (el.id === 'hdmi' && el.value) return changeTV('hdmi',{value:el.value});
  if (el.dataset.control) {
    const name = el.dataset.control, value = el.type === 'range' ? +el.value : el.value;
    return changeTV('picture',{name,value,context:displayedTV.context,expected:displayedTV.picture[name].value});
  }
  if (el.closest('.timeline')) await playback('seek',Math.min(+el.value,player.duration));
  if (el.closest('.volume')) await volume('volume',+el.value,el.dataset.target);
}
document.addEventListener('change', ({target:el}) => {
  if (el.dataset.look) {
    try {localStorage.setItem('cb1.remote.'+el.dataset.look,el.value);}catch{}
    remoteAppearance(state);
    return;
  }
  change(el).catch(report).finally(() => {
    delete el.dataset.busy;
    delete el.dataset.target;
    schedule(100);
  });
});
sheet.addEventListener('submit', event => {
  event.preventDefault();
  if (event.target.id === 'typing') native('text',$('#sendText').value).then(closeSheet).catch(report);
  if (event.target.id === 'pair') pairTV($('#address').value.trim()).catch(report);
});
sheet.addEventListener('cancel', event => { event.preventDefault(); goBack(); });
sheet.addEventListener('click', event => { if (event.target === sheet) closeSheet(); });
let drag = null;
$('dialog header').addEventListener('pointerdown', event => {
  if (event.target.closest('button')) return;
  event.currentTarget.setPointerCapture(event.pointerId);
  drag = event.clientY;
});
$('dialog header').addEventListener('pointerup', event => {
  if (drag !== null && event.clientY-drag > 52) closeSheet();
  drag = null;
});

let nextFullState = 0;
function schedule(delay) {
  clearTimeout(timer);
  if (!active || document.hidden) return;
  if (updating) queuedDelay = delay;
  else timer = setTimeout(poll,delay);
}
async function poll() {
  if (!active || document.hidden || updating) return;
  updating = true;
  queuedDelay = undefined;
  try {
    const transport = player.playing && (!screen || screen === 'pad') && performance.now()<nextFullState;
    const data = await api('remoteState',transport ? {serial:player.serial,transportOnly:true} : {});
    if (!active || document.hidden || !data) return;
    sampledAt = performance.now();
    if (data.player.transportOnly) {
      if (data.player.serial !== player.serial) { nextFullState = 0; return; }
      data.player = {...player,...data.player};
    } else nextFullState = sampledAt+3000;
    const old = player, hadRenderer = hasRenderer();
    state = data;
    remoteAppearance(data);
    player = state.player;
    if(screen==='queue'&&(!player.music||player.serial!==old.serial))closeSheet();
    if(screen==='queue'&&(player.position!==old.position||player.shuffled!==old.shuffled||player.repeat!==old.repeat))
      rerender();
    const key = JSON.stringify([player.music,player.playing,player.serial,player.title,player.chapters?.length]);
    if (key !== titleKey) {
      if (['pad','chapters','item'].some(page => screen === page || trail.includes(page)) ||
          (screen === 'tracks' && (!player.playing || player.serial !== old.serial))) closeSheet();
      titleKey = key;
      if (player.playing) openingUntil = 0;
      render();
      if (player.playing) service('poster').then(({poster:src}) => {
        if (titleKey !== key || !active || !src || !/^data:image\/(jpeg|png);base64,/.test(src)) return;
        const image = new Image();
        image.alt = '';
        image.src = src;
        const wash = image.cloneNode();
        wash.className = 'wash';
        $('.art div').replaceChildren(wash, image);
      }).catch(() => {});
    }
    if (screen === 'tracks') {
      // Preserve the pressed button and scroll position across playback updates.
      if (hadRenderer !== hasRenderer() || JSON.stringify(old.audio) !== JSON.stringify(player.audio) ||
          JSON.stringify(old.subtitles) !== JSON.stringify(player.subtitles)) rerender();
      else syncTracks();
      if (trackTab === 'render') syncRenderer();
    }
    if (Date.now() >= nextTV) {
      nextTV = Date.now()+(tv.pending ? 900 : paired() ? 5000 : 30000);
      syncTV();
    }
    reconnecting(false);
    refresh();
    enableKeyboard();
  } catch (error) {
    if (active && !document.hidden && error.message !== 'stale-player') reconnecting(true);
  } finally {
    updating = false;
    const interactive = tv.pending || screen === 'keyboard' || screen === 'tracks' || performance.now()<openingUntil;
    const delay = player.playing ? 320 : 1500;
    schedule(queuedDelay ?? (main.inert ? 3000 : interactive ? 1000 : delay));
  }
}
function start() {
  nextFullState = 0;
  nextTV = 0;
  schedule(0);
}
document.addEventListener('visibilitychange', () => {
  release();
  if (document.hidden) {
    clearTimeout(timer);
    clearTimeout(progressTimer);
  } else start();
});
window.addEventListener('pageshow', event => { if (event.persisted) start(); });
start();
