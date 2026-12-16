# ynotbit — why not bit?

[English](README.md) | **Deutsch** | [Español](README.es.md) | [Français](README.fr.md) | [Português (Brasil)](README.pt-BR.md) | [日本語](README.ja.md) | [한국어](README.ko.md) | [简体中文](README.zh-CN.md) | [繁體中文](README.zh-TW.md) | [Русский](README.ru.md) | [Українська](README.uk.md)

Ein kompakter Bitmessage-Client für den Desktop auf Basis von [notbit](https://github.com/bpeel/notbit),
von [yshurik](https://github.com/yshurik). **Aktuelle Version: 0.9.0.**

ynotbit bewahrt die Schlüssel der Identitäten in einem passwortgeschützten Tresor auf und die
Korrespondenz in einem eigenen, verschlüsselten Postfach-Dokument. Sein Relay ohne Schlüssel
sammelt weiter Netzwerkobjekte, während der Tresor gesperrt ist. Beim Entsperren prüft es die
aufbewahrten Objekte und speichert passende Briefe im Postfach.

![ynotbit zeigt einen Markdown-Brief von einem Kontakt mit Namen](docs/images/de/desktop.png)

| Chats | Abonnements | Bilder in einem Brief | Antworten |
|---|---|---|---|
| ![Ein Chat: Markdown-Nachrichten mit Zustellhäkchen, neben der Liste der Chats](docs/images/de/chats.png) | ![Der Feed: die Beiträge aller abonnierten Absender in einem Strom, darüber das Feld für einen eigenen Beitrag](docs/images/de/subscriptions.png) | ![Ein Brief mit einem Bild](docs/images/de/pictures.png) | ![Eine Antwort, die den Brief im selben Editor zitiert](docs/images/de/reply.png) |

| Kanäle | Kontakte | An einen Kontakt schreiben |
|---|---|---|
| ![Ein Kanal mit Beiträgen der Mitglieder](docs/images/de/channels.png) | ![Das Adressbuch](docs/images/de/contacts.png) | ![Der Briefeditor mit dem Namen des Empfängers](docs/images/de/composer.png) |

## Download

[**Version v0.9.0**](https://github.com/yshurik/ynotbit/releases/tag/v0.9.0) — fertige, in CI
getestete Downloads für Linux (x86_64), macOS (Apple Silicon) und Windows (x86_64). Was jeder
Build garantiert und was nicht, steht unten unter [Aktuelle Grenzen](#aktuelle-grenzen).

**macOS:** Die App ist nur ad hoc signiert und nicht notarisiert, deshalb hält macOS die
heruntergeladene Kopie in Quarantäne. Nachdem du `ynotbit.app` nach `/Applications` verschoben
hast, hebe die Quarantäne einmal auf:

```sh
sudo xattr -cr /Applications/ynotbit.app
```

Ist die Systemsprache Deutsch, erscheint die Oberfläche auf Deutsch. Die Sprache lässt sich auch
unter **Einstellungen → Darstellung** wählen (gilt nach einem Neustart).

## Die App benutzen

1. Erstelle oder öffne eine `.bmvault`-Datei. **Datei → Neuer Tresor…** (oder **Tresor erstellen**
   auf dem Sperrbildschirm) öffnet einen Dialog, der den Tresor und seine erste Identität anlegt,
   aus zufälligen Schlüsseln oder einer geheimen Phrase, wahlweise mit der Suche nach einer
   kürzeren Adresse. **Identität → Identität erstellen…** nutzt denselben Dialog; du kannst auch
   `keys.dat` importieren oder einem Kanal mit seiner gemeinsamen Phrase und der erwarteten Adresse
   beitreten.
2. Erstelle oder öffne ein `.bmmail`-Dokument in Dokumente oder einem anderen beschreibbaren Ordner.
3. Wähle **Brief schreiben**, wähle den Absender und dann einen Empfänger: Tippe den Namen eines
   Kontakts oder eine BM-Adresse, oder nutze die Kontakte-Schaltfläche neben **An**.
   Änderungen werden automatisch im verschlüsselten Postfach gespeichert.
4. Wähle **Senden**. Vorhandene Entwürfe haben eine Schaltfläche **Bearbeiten / Senden**.
5. Verfolge den Fortschritt im **Postausgang**. Schlüsselsuche und Arbeitsnachweis können dauern;
   die Bestätigung des Empfängers kommt asynchron und ist keine Lesebestätigung.
6. Sperre den Tresor, wenn du fertig bist. Die Vorbereitung pausiert, das Postfach schließt sich,
   und das Relay verarbeitet weiter die bereits übergebenen verschlüsselten Netzwerkobjekte.

Wer dir schreibt, mit einem Brief an eine deiner Identitäten oder per Chat, kommt von selbst ins
Adressbuch, sobald die Post eintrifft, jeweils mit einem Namen aus der Adresse (etwa Noble Llama
of Discourse, den du unter **Kontakte** ändern kannst). Eine Rundsendung oder ein Kanalbeitrag
bringt niemanden hinzu. Nimmst du jemanden aus dem Buch, bleibt die Person draußen, wie oft sie
auch schreibt; fügst du sie von Hand wieder hinzu, wird sie wieder automatisch aufgenommen. Um
jemand anderem einen Namen zu geben, klicke auf die Schaltfläche mit Person und Plus neben der
Adresse in einem Brief oder oben in einem Chat, oder nutze **Kontakte → Kontakt hinzufügen…**.
Namen erscheinen dann in der Nachrichtenliste, im Leser und im Briefeditor, immer neben der vollen
Adresse.

Zum Chatten öffne **Chats** in der Leiste links und wähle **Neuer Chat**: Tippe den Namen eines
Kontakts oder eine BM-Adresse und wähle die Identität, als die du chattest, wenn du mehrere hast.
Nachrichten sind Markdown; Enter sendet, Umschalt+Enter beginnt eine neue Zeile. Ein Chat behält
seine Identität, daher sind dieselbe Person unter zwei Identitäten zwei Chats. Das Häkchen unter
deiner Nachricht zeigt, wie weit sie gekommen ist: wartend, ins Netzwerk gesendet, zugestellt (die
Bestätigung des Empfängers, keine Lesebestätigung). Eine Chatnachricht lebt 24 Stunden im
Netzwerk, und eine, die bis dahin nicht zugestellt ist, erscheint als abgelaufen; Chats bleiben in
deinem Postfach und seinen Sicherungen, aber nicht im Posteingang.

Um den Rundsendungen eines Absenders zu folgen, öffne **Abonnements** und wähle **+ Abonnieren…**
(oder **Identität → Rundsendungen abonnieren…**) und gib dann seine BM-Adresse an oder einen
Nickname wie `@ben`, den ein nickbot für dich nachschlägt (seine Antwort dauert ein paar Minuten);
die Beiträge erscheinen als Feed. Neue Postfächer folgen bereits dem Bitmessage-Digest und den
Update-Hinweisen von ynotbit. Die Seite öffnet mit **Feed**: die Beiträge aller abonnierten
Absender in einer Liste, die neuesten zuerst, jeweils mit dem Absender oben und neben der Adresse
Schaltflächen, um sie zu kopieren, dem Absender einen Brief zu schreiben und einen nickbot nach
seinem Nickname zu fragen; wähle einen Absender, um nur seine Beiträge zu sehen (dieselben
Schaltflächen stehen in der Kopfzeile), und klicke mit der rechten Maustaste auf einen Absender
(oder den Feed) für **Alle als gelesen markieren**. Ein langer Beitrag zeigt seine ersten Zeilen,
so viele, wie die Spalte der Schaltflächen daneben hoch ist, mit **Mehr anzeigen** darunter;
**Weniger anzeigen** klappt ihn wieder zu.

Der Stern am rechten Ende der ersten Zeile eines Beitrags behält den Beitrag. **Markiert**, der
Eintrag unter dem Feed, listet die behaltenen Beiträge, den zuletzt markierten zuerst, jeweils mit
dem Absender oben; nimm den Stern weg, und der Beitrag verschwindet von dort. Ein archivierter
Beitrag bleibt unter **Markiert** (seine Schaltfläche Archivieren ist aus), und einer im
Papierkorb erscheint dort nicht.

Oben im **Feed** ist ein Feld, um selbst einen Beitrag zu schreiben: Klicke auf „Was beschäftigt
dich?“, und es öffnet sich mit der Identität, von der aus du postest (kein Kanal: Ein Kanal hat
keine Abonnenten; schreib in ihm von seiner Seite aus), dem Markdown-Editor des Briefeditors mit
seinen Schaltflächen für fett, kursiv, Code, Link und Bild, und **Posten** (Strg+Enter, Cmd+Enter
auf dem Mac). Die erste Zeile des Texts ist der Betreff des Beitrags. Was du tippst, wird einen
Moment nach dem Aufhören als Entwurf im Postfach gespeichert, damit Verlassen der Seite oder
Beenden ihn nicht verliert, und das Feld hat ihn beim nächsten Mal wieder; leerst du das Feld,
kommt der Entwurf in den Papierkorb. **Im Briefeditor öffnen** nimmt den Text dorthin mit, als
denselben Entwurf. Ab der Hälfte des Platzes, den ein Brief hat, zeigt das Feld, wie viel davon der
Text einnimmt; über dem Limit ist die Anzeige rot und Posten ist aus. Nach Posten verfolgt eine
Zeile unter dem Feld den Beitrag: Arbeitsnachweis wird vorbereitet, wird gesendet, gesendet, oder
warum er nicht rausging. Der erste Beitrag von einer Identität abonniert diese Identität, damit der
Beitrag aus dem Netzwerk in den Feed zurückkommt, schon gelesen.

ynotbit horcht außerdem still auf die Rundsendungen aller, mit denen du zu tun hast: deiner
Kontakte und aller, denen du schreibst, mit denen du chattest oder von denen du Post bekommst
(außer Kanälen). Ein solcher Absender erscheint erst unter **Abonnements**, wenn er einen Beitrag
veröffentlicht hat oder wenn du ihn bewusst abonnierst; die Liste setzt den Absender mit dem
neuesten Beitrag nach oben. Ein Postfach von früher wird einmal nachgeholt, ebenso alles, was ein
PyBitmessage-Import mitbringt.

Um einem Brief ein Bild hinzuzufügen, nutze die Schaltfläche **+** im Briefeditor, das
Kontextmenü, oder lege Bilddateien auf dem Brief ab. Dateien jeder anderen Art werden genauso
angehängt (**Dateien anhängen...** im Menü **+**, die Büroklammer im Beitragsfeld des Feeds oder
Ablegen irgendwo auf dem Briefeditor) und erscheinen als Chip mit Name und Größe. Klicke in einem
Brief auf eine Datei, um sie zu speichern, oder ziehe sie in einen Ordner; eine gespeicherte Datei
trägt die Download-Markierung des Systems, daher fragt das System nach, bevor es ein Programm
ausführt, das dir jemand geschickt hat.

Das Schließen des Fensters beendet ynotbit nicht. Es läuft im Infobereich weiter (in der
Menüleiste unter macOS) und empfängt weiter, und das Menü des Symbols hat **ynotbit anzeigen** oder
**ynotbit ausblenden**, **Neuer Brief**, **Neuer Chat**, **Einstellungen…** und **Beenden**. Wähle
**Beenden**, um die App zu beenden (unter Windows und Linux steht es auch im Menü **Datei**). Wo ein
Desktop keinen Infobereich hat (GNOME ohne seine Erweiterung), beendet das Schließen des Fensters
die App wie bisher. Ein erneuter Start von ynotbit zeigt das Fenster der bereits laufenden App.

**Datei → Postfach und Tresor sichern** speichert beide Dokumente. Bewahre beide auf: Ein Postfach
allein kann seinen Schlüssel nicht wiederherstellen. Eine Passwortänderung macht alte Kopien des
Tresors oder Sicherungen nicht ungültig. Der Import lässt die ursprüngliche unverschlüsselte
`keys.dat` unverändert.

**Datei → PyBitmessage-Daten importieren…** übernimmt Identitäten, Kanäle, Adressbuch,
Abonnements und Briefe einer PyBitmessage-Installation in den geöffneten Tresor und das geöffnete
Postfach. Der Import sucht im üblichen Ordner von PyBitmessage (`~/Library/Application Support/PyBitmessage`
unter macOS, `%APPDATA%\PyBitmessage` unter Windows, `~/.config/PyBitmessage` unter Linux), oder du
wählst den Ordner; er zeigt, was der Ordner enthält, und importiert mit Fortschrittsbalken und
Restzeit. Briefe behalten ihr Datum und ob sie gelesen wurden; Briefe, die PyBitmessage noch nicht
gesendet hatte, werden zu Entwürfen, und nichts wird gesendet. Die Dateien von PyBitmessage werden
nur gelesen, daher kann es weiterlaufen, und ein erneuter Import fügt nur hinzu, was fehlt.
Netzwerkdaten, gespeicherte öffentliche Schlüssel, die Sperrliste und die Freigabeliste werden
nicht importiert.
Die Absender der importierten Briefe und die Empfänger der gesendeten kommen ins Adressbuch,
jeweils mit einem Namen aus ihrer Adresse.
Liegen Daten von PyBitmessage auf dem Computer, wird einem Postfach, das den Import noch nicht
hinter sich hat, der Import bei jedem Öffnen oder Erstellen angeboten, bis er erledigt ist oder du
Nicht mehr fragen wählst. Nach dem Import erinnert ynotbit daran, dass PyBitmessage seine Daten,
darunter deine privaten Schlüssel, unverschlüsselt speichert, damit du nach dem vollständigen
Umzug überlegen kannst, seinen Ordner zu löschen; ynotbit löscht ihn nie.

**Nicknames.** Ein *nickbot* ist ein Dienst, der Bitmessage-Adressen kurze Namen gibt: `@ben` für
eine Person, `/echobot` für einen Bot, `#general` für einen Kanal. **Einstellungen → Nickbots**
listet bis zu fünf davon (der erste ist der Standard; jeder hat eine Farbe aus den Zitatebenen
eines Briefs, und ein Nickname erscheint in der Farbe des nickbots, der für ihn bürgt).
**Kontakte → Personen finden…** fragt einen nickbot nach einem Nickname, einem Namen oder einer
Adresse und fügt das Gefundene dem Adressbuch hinzu, **+ Abonnieren…** nimmt einen `@`-Nickname
statt einer Adresse, und der Dialog für eine neue Identität registriert den Nickname der neuen
Identität beim Standard-nickbot, sofern du das nicht ausschaltest. Die Schaltfläche **?** neben
der Adresse eines Kontakts ohne Nickname, in einem Brief oder oben in einem Chat, fragt den
Standard-nickbot danach. Anfragen werden aus einem Kanal gesendet, den jedes ynotbit hat, daher kann
der nickbot nicht erkennen, wer fragt; sie dauern ein paar Minuten. Der Dienst selbst ist
`nickbot/` (Go): siehe [docs/nickbot.md](docs/nickbot.md).

**Programme und KI-Assistenten.** **Einstellungen → API und KI** lässt Programme auf diesem
Computer ynotbit nutzen: eine REST-API mit Schlüsseln, die jeweils nur tun, was du erlaubst (nur
lesen, Vollzugriff oder eine Auswahl aus acht Bereichen wie Briefe senden, Beiträge veröffentlichen
oder Kontakte verwalten), einen Ereignisstrom über WebSocket oder Server-Sent Events, der neue
Briefe, Chats und Änderungen der Zustellung meldet, sobald sie geschehen, und einen MCP-Server,
damit KI-Assistenten wie Claude lesen und, wenn du es erlaubst, schreiben können. Ist **Mich
fragen** an, wird nichts, was ein Assistent schreibt, gesendet, bevor du auf Erlauben klickst.
**API-Explorer öffnen** zeigt die Dokumentation der REST-API in deinem Browser, wo sich jede
Anfrage ausprobieren lässt (Swagger UI, in die App eingebaut). Die Schnittstelle lauscht nur auf
127.0.0.1 und ist aus, bis du sie einschaltest: siehe [docs/local-api.md](docs/local-api.md).

## Funktionen

- Portabler Tresor: Argon2id (64 MiB, 3 Durchläufe) und XChaCha20-Poly1305; geschützte
  Speicherbereiche für Schlüssel; Passwortänderungen; Bezeichnungen für Identitäten;
  deterministische v3/v4-Kanäle. Ein Dialog erstellt einen Tresor mit seiner ersten Identität:
  zufällige Schlüssel oder Schlüssel aus einer geheimen Phrase, abgeleitet wie in PyBitmessage,
  wahlweise mit der Suche nach einer kürzeren Adresse.
- SQLCipher-Postfach: Entwürfe, Nachrichtentexte, Adressen, öffentliche Schlüssel,
  Zustellprotokolle, Bestätigungstokens, Abonnements und Prüfpunkte bleiben verschlüsselt.
  Vorhandene v1-Postfächer werden in einer Transaktion migriert, ohne Entwürfe zu verlieren.
- Senden mit öffentlichen Empfängerschlüsseln; Suche nach öffentlichen Schlüsseln v2/v3/v4 und
  Antworten darauf; abbrechbarer Arbeitsnachweis im Hintergrund auf allen CPU-Kernen bis auf einen
  und auf der GPU (Metal unter macOS, sonst OpenCL); dauerhafter Postausgang und Zustellverlauf.
- Entschlüsselung direkter Nachrichten und Prüfung des Absenders; Bestätigungen; begrenzte
  automatische Wiederholung bei Ablauf; Wiederholen und Abbrechen von Hand; Antworten mit dem
  authentifizierten Schlüssel des Absenders. Ein Abbruch kann bereits weitergeleitete Objekte nicht
  zurückholen.
- Adressbuch: Kontakte mit lokalen, privaten Namen, im verschlüsselten Postfach gespeichert und nie
  gesendet. Wer dir schreibt, wird beim Eintreffen der Post hinzugefügt, und ein Klick fügt jeden
  aus einem Brief oder Chat hinzu; Namen in der Liste, im Leser und im Briefeditor (Vervollständigung
  nach Namen und eine Kontaktauswahl); die volle Adresse bleibt neben einem Namen immer sichtbar.
- Kanäle heißen `#<name>`. Der Name eines öffentlichen Kanals ist seine gemeinsame Phrase
  (`bitmessage` ist `#bitmessage`); ein geheimer hat einen eigenen Namen und eine verdeckt
  eingegebene Phrase. Ältere Namen `[chan] <phrase>` werden beim Öffnen des Tresors zu `#<phrase>`.
  Kanäle haben eine Auswahl mit Namen, eigene Nachrichtenlisten und Suche und die Aktion In den
  Kanal schreiben. Ein Beitrag in einem Kanal ist ein Brief an ihn, so wie PyBitmessage ihn sendet:
  **Anonym** (vom Kanal selbst signiert, die Voreinstellung) oder **Persönlich** (von einer deiner
  Identitäten signiert). Die Kanalliste lässt sich zu einer Spalte von Identicons mit Punkten für
  Ungelesenes einklappen. BM-Adressen stehen in einer Schrift mit fester Breite; jede Adresse hat
  ein Identicon im Stil von GitHub.
- Der Leser rahmt jeden Brief nach seiner Art (persönlich, persönlich im Kanal, anonymer
  Kanalbeitrag, Rundsendung) und bietet die Ansichten Klartext, Text, Markdown und Hex; Markdown
  und unlesbare Binärdaten erkennt er selbst. Betreff, Details und Text scrollen zusammen.
- Die Nachrichtendetails richten Absender- und Empfängeradresse aneinander aus, färben eine
  erfolgreiche Bestätigung und zeigen den aufgezeichneten Zustellverlauf: vorbereitet, Schlüssel
  verfügbar, an Peers gesendet, bestätigt oder im Postfach empfangen.
- Veröffentlichen von Rundsendungen (Objekte v4/v5) und **Abonnements**: abonnierte Absender in
  einer Leiste wie der Kanalliste und die Beiträge jedes Absenders als Feed von Karten mit Text
  kopieren, Im Fenster öffnen, Archivieren und In den Papierkorb, einem Stern, um einen Beitrag zu
  behalten (die behaltenen stehen unter **Markiert**), und einer Schaltfläche neben der Adresse des
  Absenders, um ihm einen Brief zu schreiben; ein Feld oben im Feed schreibt einen eigenen Beitrag.
  Neue Postfächer folgen dem Bitmessage-Digest. Gemeinsame Kanäle, Ordnersuche im Hintergrund,
  Lesestatus, Archiv, Papierkorb und Wiederherstellen sowie ausdrückliches endgültiges Löschen.
- **Chats**: Unterhaltungen zu zweit auf einer Seite des Hauptfensters. Die Liste zeigt Bild und
  Namen jedes Gegenübers, die neueste Nachricht mit ihrer Zeit, ein Zustellhäkchen für deine und
  die Zahl der ungelesenen, mit der Summe als Plakette auf dem Chats-Symbol; die Unterhaltung zeigt
  Markdown-Nachrichten in Sprechblasen mit Zeit und Häkchen. Ein Chat besteht zwischen einer deiner
  Identitäten und einem Gegenüber und behält diese Identität. Enter sendet, Umschalt+Enter beginnt
  eine Zeile; Links fragen erst nach und öffnen nur `https`. Eine Chatnachricht ist eine gewöhnliche
  Bitmessage-Nachricht mit leerem Betreff und einem kleinen JSON-Text, die das Netzwerk 24 Stunden
  behält; sie nutzt Arbeitsnachweis, Veröffentlichung und Bestätigung eines Briefs, bleibt aus dem
  Posteingang heraus und bleibt in deinem Postfach und seinen Sicherungen, nachdem das Netzwerk sie
  verworfen hat.
- **Ungelesen-Zähler**: Die Symbole Posteingang, Kanäle, Abonnements und Chats in der linken Spalte
  tragen Plaketten mit ihrer Zahl an Ungelesenem, und die Summe steht auf dem App-Symbol im Dock, in
  der Taskleiste oder im Starter, wo das System eine anzeigt (**Einstellungen → Mitteilungen →
  App-Symbol** schaltet sie aus).
- Update-Hinweise: Signierte Rundsendungen von der Release-Adresse von ynotbit
  (`BM-2666hf5eAbjCJMaPwC7eG3Um55QJGM`) zeigen ein Banner, wenn eine neuere Version erschienen ist,
  ohne Abonnement; **Einstellungen → Mitteilungen** schaltet sie aus.
- Töne: **Einstellungen → Mitteilungen** spielt einen Ton bei einem neuen Chat oder einer neuen
  E-Mail, aus einem Thema von WAV-Dateien. Das eingebaute Thema ist retro, seine beiden Klänge
  erzeugt `scripts/make-default-theme.py`; ein Thema ist ein ZIP mit `new-chat.wav` und
  `new-mail.wav`, das dieselbe Seite hinzufügt.
- Ein separates notbit-Relay unter Linux, macOS und Windows erhält keine Schlüssel von Tresor oder
  Postfach. Es meldet sich bei Peers als `/ynotbit:<version>/`. Seine begrenzte lokale
  Warteschlange nimmt Netzwerkobjekte an, prüft den Arbeitsnachweis und zeichnet Annahme, Ablehnung
  und Angebote an verbundene Peers auf. Der Empfangszustand übersteht Neustarts.
  Mit Peers, die es anbieten (PyBitmessage, MiNode), wechselt die Verbindung nach dem Handshake zu
  TLS, wie bei PyBitmessage: anonymes ECDH, das den Verkehr vor einem passiven Beobachter verbirgt,
  den Peer aber nicht authentifiziert.
- Netzwerkobjekte liegen in einer SQLite-Datei, `objects.sqlite`, die das Relay schreibt und auf
  die Aufbewahrungsgrenzen kürzt und die App liest, sodass neue Objekte beim nächsten Aktualisieren
  ins Postfach gelangen.
- Der Desktop nutzt Qt Widgets, ohne QML oder Qt Quick. Eine gezeichnete Liste hält höchstens drei
  Seiten mit je 100 Nachrichtenübersichten und lädt nur den Text der ausgewählten Nachricht.
- Der Briefeditor ist ein visueller Markdown-Editor. Das Zeichen neben jedem Absatz (¶, H1–H6,
  Liste, Code) öffnet **Umwandeln in**, wie in MarkText. Antworten zitieren den Brief im E-Mail-Stil
  mit `>` im selben Editor: Zitierter Text lässt sich bearbeiten, bleibt aber zitiert, und der Leser
  zeigt Zitatebenen als farbige Balken. Briefe lassen sich weiterleiten.
- Bilder reisen im Brief als Standard-Markdown-URLs `data:`, verkleinert, bis sie in einen Brief
  passen, da Bitmessage keine Anhänge kennt. Der Leser zeigt sie, auch die eingebetteten Bilder von
  PyBitmessage; nur PNG, JPEG, GIF und WebP werden geladen. Andere Dateien reisen auf dieselbe Weise
  vollständig mit, als Referenzlink, dessen URL `data:` die Datei benennt (`[report.pdf][file1]` und
  `[file1]: data:application/pdf;name=report.pdf;base64,...`), sodass ein Brief etwa 190 KB an
  Datei fasst. Eine Antwort nennt die Dateien des beantworteten Briefs; eine Weiterleitung trägt sie
  weiter.
  Dargestellte Nachrichten nutzen ein sicheres Markdown-Dokument, das keine lokalen Dateien und keine
  entfernten Bilder lädt. Die Darstellung folgt standardmäßig dem Farbschema des Systems und lässt
  sich auf hell oder dunkel stellen.
- Oberfläche auf Englisch, Deutsch, Spanisch, Französisch, brasilianischem Portugiesisch,
  vereinfachtem und traditionellem Chinesisch, Japanisch, Koreanisch, Russisch und Ukrainisch.
  Sie folgt der Systemsprache, oder wähle eine unter **Einstellungen → Darstellung** (gilt nach
  einem Neustart). Datumsangaben folgen der gewählten Sprache.
- Anzahl der Peers, Offline-Modus, Neustart des Knotens und eine Seite **Einstellungen** im
  Hauptfenster (das Zahnrad in der Leiste oder **Datei → Einstellungen…**) mit den Bereichen
  Netzwerk (zusätzlicher Peer, SOCKS5-Proxy, eingehende Verbindungen, Router-Port), Speicher,
  Senden, Darstellung, Mitteilungen, Nickbots, API und KI sowie Sicherheit; einstellbare
  Aufbewahrung des Netzwerk-Caches, zuletzt benutzte Dokumente und eine gemeinsame Sicherung.

Die Zustellung unterscheidet **in Warteschlange → Schlüssel wird angefragt → Bestätigung wird
vorbereitet → Arbeitsnachweis → warte auf Peers → warte auf Bestätigung → bestätigt**.
Rundsendungen und Kanalnachrichten können als **veröffentlicht** enden, ohne Empfangsbestätigung.
Ein Angebot an Peers beweist nicht, dass jeder Peer oder der endgültige Empfänger es erhalten hat.

## Bauen und testen

Voraussetzungen: CMake 3.22+, C++20, Qt 6.8+ (Core, Gui, Widgets, Network, Multimedia, Test),
OpenSSL, libsodium, SQLCipher, pkg-config, Ninja.
Python 3 führt die Loopback-Relay-Tests aus. Autoconf, Automake, make und Tcl werden gebraucht,
wenn die festgelegten Speicherabhängigkeiten aus dem Quellcode gebaut werden.

```sh
scripts/build-dependencies.sh /absolute/scratch /absolute/deps
export PKG_CONFIG_PATH=/absolute/deps/lib/pkgconfig
cmake -S . -B build -G Ninja \
  -DCMAKE_PREFIX_PATH=/absolute/Qt/6.8.3/macos \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

Unter Linux nutze das Verzeichnis `gcc_64` deiner Qt-Installation. Das Ziel der ausführbaren Datei
ist `ynotbit`; macOS erzeugt `ynotbit.app`. Tests nutzen temporäre Dokumente und Loopback-Peers,
nie Nachrichten im öffentlichen Netz. Die unabhängigen Wire-Fixtures lassen sich mit
`tests/generate_wire_fixtures.py` und Python cryptography 50.0.1 neu erzeugen; die normale
Testsuite braucht dieses Paket nicht.

Unter Windows baue mit MSVC und Ninja; hole OpenSSL, libsodium und SQLCipher über
[vcpkg](https://github.com/microsoft/vcpkg) (Manifest `vcpkg.json`, Triplet `x64-windows`) statt
über `build-dependencies.sh`, und übergib
`-DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake`. Die genaue, in CI geprüfte
Abfolge für alle drei Plattformen steht in `.github/workflows/release.yml`.

Übersetzungen liegen in `translations/ynotbit_<lang>.ts` und lassen sich mit Qt Linguist oder
jedem Texteditor bearbeiten. Nach Änderungen an sichtbaren Texten im Code führe
`cmake --build build --target update_translations` aus, um die Dateien aufzufrischen;
`scripts/check-translations.py` (auch ein Test) schlägt bei unübersetzten Einträgen oder kaputten
Platzhaltern `%1` fehl. Fehlermeldungen der Speicher- und Protokollschichten sammelt
`scripts/update-error-catalog.py`.

Die README-Screenshots stammen aus Demodaten, nicht aus einem echten Postfach. Erzeuge sie neu mit
`cmake --build build --target readme_screenshots` und
`QT_QPA_PLATFORM=offscreen build/readme_screenshots docs/images`; die deutschen, mit deutschen
Demo-Briefen, mit `... docs/images/de de`.

Um einen Build zur Weitergabe zu verpacken, mit den Laufzeitbibliotheken von Qt:

```sh
# macOS
scripts/package-macos.sh /absolute/build /absolute/ynotbit-macos-arm64.zip /absolute/Qt/6.8.3/macos
# Linux — ein einzelnes, eigenständiges AppImage mit linuxdeploy
scripts/package-linux.sh /absolute/build /absolute/ynotbit-x86_64.AppImage /absolute/Qt/6.8.3/gcc_64
```
```powershell
# Windows
scripts/package-windows.ps1 -BuildDir C:\absolute\build -OutputZip C:\absolute\ynotbit-windows-x86_64.zip `
  -QtBinDir C:\absolute\Qt\6.8.3\msvc2022_64\bin -VcpkgBinDir C:\absolute\build\vcpkg_installed\x64-windows\bin
```

## Dokumente, Netzwerkdaten und Portabilität

Tresor- und Postfach-Dokumente liegen, wo du willst. Das Verzeichnis für Knoten und Cache ist
`ynotbit` am Ort für Anwendungsdaten von Qt (`~/.local/share/ynotbit` unter Linux). Versionen vor
0.7.2 führten es als `NotbitDesktop/Notbit Desktop`; der erste Start einer neueren Version
verschiebt diesen Ordner und die Einstellungen auf die neuen Namen.
`--data-dir /absolute/path` legt den Knotenordner fest. `--portable` nutzt `./notbit-data/node`
relativ zum Startverzeichnis. `--offline` startet ohne Netzwerkverbindungen. Das Relay stoppt,
wenn die Anwendung endet. Das Relay nimmt eingehende Verbindungen auf Port 8444 an (nie, wenn ein
Proxy gesetzt ist) und bittet den Router, diesen Port per UPnP zu öffnen;
**Einstellungen → Netzwerk** schaltet beides aus.

Die Standardaufbewahrung beträgt 2 GiB / 90 Tage, vom Relay in `objects.sqlite` im Knotenordner
gehalten; ändere sie unter **Einstellungen → Speicher**.
Die lokale Aufbewahrung kann den Ablauf im Protokoll überdauern, sodass eine spätere Prüfung nach
dem Entsperren möglich ist. Das Verwerfen eines aufbewahrten Objekts kann eine spätere
Wiederherstellung verhindern; bereits im Postfach gespeicherte Briefe sind nicht betroffen. Der
Arbeitsnachweis läuft auf allen CPU-Kernen bis auf einen und auf der GPU, wenn es eine gibt;
`YNOTBIT_NO_GPU=1` überlässt ihn der CPU.

## Aktuelle Grenzen

Dies ist weiterhin Software in Entwicklung. Lokale Tests decken die Migration von Dokumenten,
fehlerhafte Objekte, Protokoll-Fixtures, echten Arbeitsnachweis, die Zustellung durch den
Controller, Sperren und erneutes Öffnen, Aktionen am Desktop und echtes Veröffentlichen über ein
Loopback-Relay ab. Das ist weder ein unabhängiges Sicherheitsaudit noch eine Bestätigung der
Interoperabilität im öffentlichen Netz. Sperren verwirft die geschützten Schlüssel und schließt
den Zugriff; dass Kopien angezeigten Klartexts durch Qt oder das System aus allem Speicher, Swap,
Absturzabbildern oder Screenshots gelöscht werden, ist nicht garantiert.

Der verpackte macOS-Build zielt auf **Apple Silicon, macOS 15.6+** und bündelt seine
Laufzeitabhängigkeiten. Er ist ad hoc signiert, weder mit Developer ID signiert noch notarisiert.
Seit 0.5.0 läuft auch im Windows-Build die notbit-Engine, über eine kleine Winsock-Schicht
(`third_party/notbit/src/ntb-win32.c`). Windows hat kein Signal, mit dem die App den Knoten sauber
stoppen kann, daher wird der Knoten beim Beenden abgebrochen; Arbeit, die der Speicher eingereiht,
aber noch nicht geschrieben hatte, geht verloren.
Der Linux-Download ist ein einzelnes AppImage. Eine einstellbare CPU-Parallelität gibt es nicht.

`.github/workflows/release.yml` baut, testet und verpackt Linux, macOS und Windows bei jedem Push
eines Tags `v*` (oder einem Start von Hand) und hängt dann die drei Archive an ein GitHub-Release.

Siehe [Verifikation](docs/verification.md), [Architektur](docs/design.md) und
[Hinweise zu Drittkomponenten](THIRD_PARTY.md). Der eigene Code von ynotbit steht unter der
MIT-Lizenz; mitgelieferte Komponenten behalten ihre eigenen Lizenzen.
