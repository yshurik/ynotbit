# ynotbit — why not bit?

[English](README.md) | [Deutsch](README.de.md) | [Español](README.es.md) | **Français** | [Português (Brasil)](README.pt-BR.md) | [日本語](README.ja.md) | [한국어](README.ko.md) | [简体中文](README.zh-CN.md) | [繁體中文](README.zh-TW.md) | [Русский](README.ru.md) | [Українська](README.uk.md)

Un client Bitmessage de bureau compact, basé sur [notbit](https://github.com/bpeel/notbit),
par [yshurik](https://github.com/yshurik). **Version actuelle : 0.9.0.**

ynotbit garde les clés des identités dans un coffre protégé par mot de passe et la correspondance
dans un document de boîte aux lettres séparé et chiffré. Son relais sans clés continue de
collecter les objets du réseau pendant que le coffre est verrouillé. Au déverrouillage, il examine
les objets conservés et enregistre dans la boîte aux lettres les lettres qui vous sont destinées.

![ynotbit affiche une lettre Markdown d’un contact nommé](docs/images/fr/desktop.png)

| Discussions | Abonnements | Images dans une lettre | Réponse |
|---|---|---|---|
| ![Une discussion : messages Markdown avec coches de remise, à côté de la liste des discussions](docs/images/fr/chats.png) | ![Le fil d’actualité : les publications de tous les expéditeurs suivis dans un seul flux, sous une zone pour écrire une publication](docs/images/fr/subscriptions.png) | ![Une lettre avec une image](docs/images/fr/pictures.png) | ![Une réponse qui cite la lettre dans le même éditeur](docs/images/fr/reply.png) |

| Canaux | Contacts | Écrire à un contact |
|---|---|---|
| ![Un canal avec les publications de ses membres](docs/images/fr/channels.png) | ![Le carnet d’adresses](docs/images/fr/contacts.png) | ![L’éditeur de lettres avec le nom du destinataire](docs/images/fr/composer.png) |

## Téléchargement

[**Version v0.9.0**](https://github.com/yshurik/ynotbit/releases/tag/v0.9.0) : des builds prêts
à l’emploi et testés en CI pour Linux (x86_64), macOS (Apple Silicon) et Windows (x86_64). Ce que
chaque build garantit, ou non, est décrit plus bas dans [Limites actuelles](#limites-actuelles).

**macOS :** l’app n’a qu’une signature ad hoc et n’est pas notarisée, si bien que macOS garde la
copie téléchargée en quarantaine. Après avoir déplacé `ynotbit.app` dans `/Applications`, levez la
quarantaine une fois :

```sh
sudo xattr -cr /Applications/ynotbit.app
```

Si la langue du système est le français, l’interface s’affiche en français. Vous pouvez aussi
choisir la langue dans **Paramètres → Apparence** (pris en compte au redémarrage).

## Utiliser l’app

1. Créez ou ouvrez un fichier `.bmvault`. **Fichier → Nouveau coffre…** (ou **Créer le coffre** sur
   l’écran de verrouillage) ouvre une seule boîte de dialogue qui crée le coffre et sa première
   identité, à partir de clés aléatoires ou d’une phrase secrète, avec en option la recherche d’une
   adresse plus courte. **Identité → Créer une identité…** utilise la même boîte de dialogue ; vous
   pouvez aussi importer `keys.dat` ou rejoindre un canal avec sa phrase partagée et l’adresse
   attendue.
2. Créez ou ouvrez un document `.bmmail` dans Documents ou un autre dossier accessible en écriture.
3. Choisissez **Écrire une lettre**, sélectionnez l’expéditeur et choisissez un destinataire :
   tapez le nom d’un contact ou une adresse BM, ou utilisez le bouton des contacts à côté de **À**.
   Les modifications sont enregistrées automatiquement dans la boîte aux lettres chiffrée.
4. Choisissez **Envoyer**. Les brouillons existants ont un bouton **Modifier / Envoyer**.
5. Suivez la progression dans la **Boîte d’envoi**. La recherche de clé et la preuve de travail
   peuvent prendre du temps ; l’accusé du destinataire est asynchrone et n’est pas un accusé de
   lecture.
6. Verrouillez le coffre quand vous avez fini. La préparation se met en pause, la boîte aux lettres
   se ferme et le relais continue de traiter les objets réseau chiffrés déjà transmis.

Les personnes qui vous écrivent, par une lettre à l’une de vos identités ou par une discussion,
entrent d’elles-mêmes dans le carnet d’adresses à l’arrivée de leur courrier, chacune avec un nom
tiré de son adresse (un nom comme Noble Llama of Discourse, que vous pouvez changer dans
**Contacts**). Une diffusion ou une publication de canal n’ajoute personne. Retirez quelqu’un du
carnet et il en reste dehors, aussi souvent qu’il écrive ; ajoutez-le de nouveau à la main et il
est de nouveau ajouté automatiquement. Pour nommer quelqu’un d’autre, cliquez sur le bouton
personne-plus à côté de son adresse dans une lettre ou en haut d’une discussion, ou utilisez
**Contacts → Ajouter un contact…**. Les noms apparaissent alors dans la liste des messages, le
lecteur et l’éditeur de lettres, toujours à côté de l’adresse complète.

Pour discuter, ouvrez **Discussions** dans la barre latérale et choisissez **Nouvelle discussion** :
tapez le nom d’un contact ou une adresse BM, et choisissez l’identité avec laquelle discuter si vous
en avez plusieurs. Les messages sont en Markdown ; Entrée envoie et Maj+Entrée commence une nouvelle
ligne. Une discussion garde son identité, si bien que la même personne avec deux de vos identités
fait deux discussions. La coche sous votre message montre où il en est : en attente, envoyé au
réseau, remis (l’accusé du destinataire, pas un accusé de lecture). Un message de discussion vit
24 heures sur le réseau, et celui qui n’a pas été remis d’ici là apparaît comme expiré ; les
discussions restent dans votre boîte aux lettres et ses sauvegardes, hors de la Boîte de réception.

Pour suivre les diffusions d’un expéditeur, ouvrez **Abonnements** et choisissez **+ S’abonner…**
(ou **Identité → S’abonner à des diffusions…**), puis donnez son adresse BM, ou un pseudo comme
`@ben` qu’un nickbot recherche pour vous (sa réponse prend quelques minutes) ; ses publications
apparaissent sous forme de fil. Les nouvelles boîtes aux lettres suivent déjà le Résumé Bitmessage
et les avis de mise à jour de ynotbit. La page s’ouvre sur **Fil d’actualité** : les publications
de tous les expéditeurs suivis dans une seule liste, les plus récentes d’abord, chacune avec son
expéditeur en haut et, à côté de l’adresse, des boutons pour la copier, écrire une lettre à
l’expéditeur et demander son pseudo à un nickbot ; choisissez un expéditeur pour ne voir que les
siennes (les mêmes boutons sont dans l’en-tête), et faites un clic droit sur un expéditeur (ou sur
le Fil d’actualité) pour **Tout marquer comme lu**. Une publication longue montre ses premières
lignes, autant que la colonne de boutons voisine est haute, avec **Afficher plus** en dessous ;
**Afficher moins** la referme.

L’étoile au bout de la première ligne d’une publication la garde. **Favoris**, l’élément sous le
Fil d’actualité, liste les publications gardées, la dernière mise en favori d’abord, chacune avec
son expéditeur en haut ; retirez l’étoile et la publication en sort. Une publication archivée reste
dans **Favoris** (son bouton Archiver est désactivé), et une publication mise à la corbeille n’y
apparaît pas.

En haut du **Fil d’actualité**, une zone permet d’écrire votre propre publication : cliquez sur
« Qu’avez-vous en tête ? » et elle s’ouvre avec l’identité depuis laquelle publier (pas un canal :
un canal n’a pas d’abonnés ; écrivez-y depuis sa page), l’éditeur Markdown de l’éditeur de lettres
avec ses boutons gras, italique, code, lien et image, et **Publier** (Ctrl+Entrée, Cmd+Entrée sur
Mac). La première ligne du texte est l’objet de la publication. Ce que vous tapez est enregistré
comme brouillon de la boîte aux lettres un instant après que vous vous arrêtez, pour que quitter
la page ou l’app ne le perde pas, et la zone le retrouve la fois suivante ; vider la zone met le
brouillon à la Corbeille. **Ouvrir dans l’éditeur de lettres** y emporte le texte, comme le même
brouillon. À partir de la moitié de la place dont dispose une lettre, la zone indique combien le
texte en occupe ; au-delà de la limite, la jauge devient rouge et Publier est désactivé. Après
Publier, une ligne sous la zone suit la publication : préparation de la preuve de travail, envoi,
envoyée, ou pourquoi elle n’est pas partie. La première publication depuis une identité abonne à
cette identité, pour que la publication revienne du réseau dans le Fil d’actualité, déjà lue.

ynotbit écoute aussi, discrètement, les diffusions de tous ceux avec qui vous êtes en contact : vos
contacts, et ceux à qui vous écrivez, avec qui vous discutez ou dont vous recevez du courrier (sauf
les canaux). Un tel expéditeur n’apparaît dans **Abonnements** qu’après avoir publié quelque chose,
ou si vous vous abonnez exprès ; la liste met en haut l’expéditeur qui a publié en dernier. Une
boîte aux lettres d’avant est rattrapée une fois, de même que tout ce qu’apporte une importation de
PyBitmessage.

Pour ajouter une image à une lettre, utilisez le bouton **+** de l’éditeur de lettres, le menu
contextuel, ou déposez des fichiers image sur la lettre. Les fichiers de tout autre type se
joignent de la même façon (**Joindre des fichiers...** dans le menu **+**, le trombone de la zone
de publication du Fil d’actualité, ou un dépôt n’importe où sur l’éditeur) et s’affichent comme une
pastille avec leur nom et leur taille. Cliquez sur un fichier dans une lettre pour l’enregistrer,
ou faites-le glisser vers un dossier ; un fichier enregistré porte la marque de téléchargement du
système, si bien que le système demande confirmation avant de lancer un programme que quelqu’un
vous a envoyé.

Fermer la fenêtre ne quitte pas ynotbit. L’app continue dans la zone de notification (la barre des
menus sur macOS), toujours en réception, et le menu de l’icône propose **Afficher ynotbit** ou
**Masquer ynotbit**, **Nouvelle lettre**, **Nouvelle discussion**, **Paramètres…** et **Quitter**.
Choisissez **Quitter** pour fermer l’app (sous Windows et Linux, c’est aussi dans **Fichier**). Là
où un bureau n’a pas de zone de notification (GNOME sans son extension), fermer la fenêtre quitte
l’app, comme avant. Relancer ynotbit affiche la fenêtre de celui qui tourne déjà.

**Fichier → Sauvegarder la boîte aux lettres et le coffre** enregistre les deux documents. Gardez
les deux : une boîte aux lettres seule ne peut pas retrouver sa clé de chiffrement. Changer un mot
de passe n’invalide pas les anciennes copies du coffre ni les sauvegardes. L’importation conserve
le `keys.dat` d’origine, en clair.

**Fichier → Importer les données de PyBitmessage…** reprend les identités, canaux, carnet
d’adresses, abonnements et lettres d’une installation de PyBitmessage dans le coffre et la boîte aux
lettres ouverts. L’importation cherche dans le dossier habituel de PyBitmessage
(`~/Library/Application Support/PyBitmessage` sur macOS, `%APPDATA%\PyBitmessage` sous Windows,
`~/.config/PyBitmessage` sous Linux), ou vous choisissez le dossier ; elle montre ce qu’il contient
et importe avec une barre de progression et le temps restant. Les lettres gardent leurs dates et
leur état lu ou non lu ; les lettres que PyBitmessage n’avait pas encore envoyées deviennent des
brouillons, et rien n’est envoyé. Les fichiers de PyBitmessage sont seulement lus, il peut donc
continuer à tourner, et relancer l’importation n’ajoute que ce qui manque. Les données réseau, les
clés publiques enregistrées, la liste noire et la liste blanche ne sont pas importées.
Les personnes qui ont écrit les lettres importées, et celles à qui les lettres envoyées étaient
adressées, entrent dans le carnet d’adresses, chacune avec un nom tiré de son adresse.
Si des données de PyBitmessage se trouvent sur l’ordinateur, l’importation est proposée à une boîte
aux lettres qui ne l’a pas encore faite chaque fois qu’elle est ouverte ou créée, jusqu’à ce que
l’importation soit faite ou que vous choisissiez Ne plus demander. Une fois l’importation faite,
ynotbit vous rappelle que PyBitmessage conserve ses données, vos clés privées comprises, sans
chiffrement, afin qu’une fois entièrement passé à ynotbit vous envisagiez de supprimer son
dossier ; ynotbit ne le supprime jamais.

**Pseudos.** Un *nickbot* est un service qui donne des noms courts aux adresses Bitmessage : `@ben`
pour une personne, `/echobot` pour un bot, `#general` pour un canal. **Paramètres → Nickbots** en
liste jusqu’à cinq (le premier est celui par défaut ; chacun a une couleur, prise parmi les niveaux
de citation d’une lettre, et un pseudo s’affiche dans la couleur du nickbot qui s’en porte garant).
**Contacts → Trouver des personnes…** demande à un nickbot un pseudo, un nom ou une adresse et
ajoute ce qu’il trouve au carnet d’adresses, **+ S’abonner…** accepte un pseudo `@` à la place
d’une adresse, et la boîte de dialogue de nouvelle identité enregistre le pseudo de la nouvelle
identité auprès du nickbot par défaut, sauf si vous le désactivez. Le bouton **?** à côté de
l’adresse d’un contact sans pseudo, dans une lettre ou en haut d’une discussion, le demande au
nickbot par défaut. Les recherches partent d’un canal que possède chaque ynotbit, si bien que le
nickbot ne peut pas savoir qui demande ; elles prennent quelques minutes. Le service lui-même est
`nickbot/` (Go) : voir [docs/nickbot.md](docs/nickbot.md).

**Programmes et assistants d’IA.** **Paramètres → API et IA** permet aux programmes de cet
ordinateur d’utiliser ynotbit : une API REST avec des clés qui ne font chacune que ce que vous
autorisez (lecture seule, accès complet, ou n’importe lesquels de huit domaines comme envoyer des
lettres, publier ou gérer les contacts), un flux d’événements par WebSocket ou Server-Sent Events
qui signale les nouvelles lettres, les discussions et les changements de remise au moment où ils
se produisent, et un serveur MCP pour que des assistants d’IA comme Claude puissent lire et, si vous
l’autorisez, écrire. Avec **Me demander** activé, rien de ce qu’écrit un assistant n’est envoyé
avant que vous cliquiez sur Autoriser. **Ouvrir l’explorateur de l’API** affiche la documentation
de l’API REST dans votre navigateur, où chaque requête peut être essayée (Swagger UI, intégré à
l’app). L’interface n’écoute que sur 127.0.0.1 et reste désactivée tant que vous ne l’activez pas :
voir [docs/local-api.md](docs/local-api.md).

## Fonctionnalités

- Coffre portable : Argon2id (64 Mio, 3 passes) et XChaCha20-Poly1305 ; zones mémoire protégées
  pour les clés ; changements de mot de passe ; libellés d’identité ; canaux déterministes v3/v4.
  Une seule boîte de dialogue crée un coffre avec sa première identité : clés aléatoires, ou clés
  dérivées d’une phrase secrète comme les dérive PyBitmessage, avec en option la recherche d’une
  adresse plus courte.
- Boîte aux lettres SQLCipher : brouillons, corps des messages, adresses, clés publiques,
  historiques de remise, jetons d’accusé, abonnements et points de contrôle restent chiffrés.
  Les boîtes aux lettres v1 existantes migrent dans une transaction sans perdre de brouillons.
- Envoi avec les clés publiques des destinataires ; recherche de clés publiques v2/v3/v4 et
  réponses ; preuve de travail en arrière-plan, annulable, sur tous les cœurs du processeur sauf un
  et sur le GPU (Metal sur macOS, OpenCL ailleurs) ; boîte d’envoi et historique de remise
  persistants.
- Déchiffrement des messages directs et vérification de l’expéditeur ; accusés ; nouvelles
  tentatives automatiques limitées à l’expiration ; nouvelle tentative et annulation manuelles ;
  réponse avec la clé authentifiée de l’expéditeur. L’annulation ne peut pas rappeler les objets
  déjà relayés.
- Carnet d’adresses : contacts avec des noms locaux et privés, gardés dans la boîte aux lettres
  chiffrée et jamais envoyés. Les personnes qui vous écrivent sont ajoutées à l’arrivée de leur
  courrier, et un clic ajoute n’importe qui depuis une lettre ou une discussion ; noms dans la
  liste, le lecteur et l’éditeur de lettres (complétion par nom et sélecteur de contacts) ;
  l’adresse complète reste toujours visible à côté d’un nom.
- Les canaux s’appellent `#<nom>`. Le nom d’un canal public est sa phrase partagée (`bitmessage`
  devient `#bitmessage`) ; un canal secret a un nom à vous et une phrase saisie masquée. Les anciens
  noms `[chan] <phrase>` deviennent `#<phrase>` à l’ouverture du coffre.
  Les canaux ont un sélecteur nommé, des listes de messages et une recherche à part, et l’action
  Écrire dans le canal. Une publication dans un canal est une lettre au canal, comme l’envoie
  PyBitmessage : **Anonyme** (signée par le canal lui-même, par défaut) ou **Personnel** (signée par
  l’une de vos identités). La liste des canaux se replie en une colonne d’identicons avec des points
  de non-lus. Les adresses BM utilisent une police à chasse fixe ; chaque adresse a un identicon
  dans le style de GitHub.
- Le lecteur encadre chaque lettre selon son type (personnelle, personnelle dans un canal,
  publication anonyme de canal, diffusion) et propose les vues brute, texte, Markdown et
  hexadécimale, en détectant lui-même le Markdown et les données binaires illisibles. L’objet, les
  détails et le corps défilent ensemble.
- Les détails du message alignent les adresses de l’expéditeur et du destinataire, colorent un
  accusé réussi et montrent la chronologie de remise enregistrée : préparé, clé disponible, envoyé
  aux pairs, confirmé, ou reçu dans la boîte aux lettres.
- Publication de diffusions (objets v4/v5) et **Abonnements** : les expéditeurs suivis dans une
  barre comme la liste des canaux, et les publications de chaque expéditeur sous forme de fil de
  cartes avec Copier le texte, Ouvrir dans une fenêtre, Archiver et Mettre à la corbeille, une étoile
  pour garder une publication (celles gardées sont dans **Favoris**), et un bouton à côté de
  l’adresse de l’expéditeur pour lui écrire une lettre ; une zone en haut du Fil d’actualité écrit
  votre propre publication. Les nouvelles boîtes aux lettres suivent le Résumé Bitmessage. Canaux
  partagés, recherche dans les dossiers en arrière-plan, état de lecture, archives, corbeille avec
  restauration, et suppression définitive explicite.
- **Discussions** : conversations à deux sur une page de la fenêtre principale. La liste montre
  l’image et le nom de chaque correspondant, le dernier message et son heure, une coche de remise
  pour les vôtres et le nombre de non-lus, avec le total en pastille sur l’icône Discussions ; la
  conversation montre les messages Markdown dans des bulles avec leur heure et leur coche. Une
  discussion se tient entre l’une de vos identités et un correspondant et garde cette identité.
  Entrée envoie, Maj+Entrée commence une ligne ; les liens demandent d’abord confirmation et
  n’ouvrent que `https`. Un message de discussion est un message Bitmessage ordinaire avec un objet
  vide et un petit corps JSON, que le réseau garde 24 heures ; il utilise la preuve de travail, la
  publication et l’accusé d’une lettre, reste hors de la Boîte de réception, et reste dans votre
  boîte aux lettres et ses sauvegardes après que le réseau l’a abandonné.
- **Compteurs de non-lus** : les icônes Boîte de réception, Canaux, Abonnements et Discussions de la
  colonne de gauche portent des pastilles avec leur nombre de non-lus, et le total s’affiche sur
  l’icône de l’app dans le Dock, la barre des tâches ou le lanceur, là où le système en affiche une
  (**Paramètres → Notifications → Icône de l’app** la désactive).
- Avis de mise à jour : les diffusions signées depuis l’adresse de publication de ynotbit
  (`BM-2666hf5eAbjCJMaPwC7eG3Um55QJGM`) affichent une bannière quand une version plus récente sort,
  sans abonnement ; **Paramètres → Notifications** les désactive.
- Sons : **Paramètres → Notifications** joue un son pour une nouvelle discussion ou un nouveau
  courriel, à partir d’un thème de fichiers WAV. Le thème intégré est rétro, ses deux sons sont
  synthétisés par `scripts/make-default-theme.py` ; un thème est un ZIP contenant `new-chat.wav` et
  `new-mail.wav`, que la même page ajoute.
- Un relais notbit séparé, sous Linux, macOS et Windows, ne reçoit aucune clé du coffre ni de la
  boîte aux lettres. Il s’identifie auprès des pairs comme `/ynotbit:<version>/`. Sa file locale
  bornée accepte les objets du réseau, valide la preuve de travail et enregistre l’acceptation, le
  rejet et les offres aux pairs connectés. L’état de réception survit aux redémarrages.
  Avec les pairs qui le proposent (PyBitmessage, MiNode), le lien passe en TLS après la poignée de
  main, comme le fait PyBitmessage : un ECDH anonyme, qui cache le trafic à un observateur passif
  mais n’authentifie pas le pair.
- Les objets du réseau vivent dans un seul fichier SQLite, `objects.sqlite`, que le relais écrit
  et élague selon les limites de conservation et que l’app lit, si bien que les nouveaux objets
  arrivent dans la boîte aux lettres à l’actualisation suivante.
- Le bureau utilise Qt Widgets, sans QML ni Qt Quick. Une liste dessinée garde au plus trois pages
  de 100 résumés de messages et ne charge que le corps du message sélectionné.
- L’éditeur de lettres est un éditeur Markdown visuel. La marque à côté de chaque paragraphe (¶,
  H1–H6, liste, code) ouvre **Transformer en**, comme dans MarkText. Les réponses citent la lettre
  à la manière du courriel avec `>` dans le même éditeur : le texte cité peut être modifié mais reste
  cité, et le lecteur montre les niveaux de citation sous forme de barres colorées. Les lettres
  peuvent être transférées.
- Les images voyagent dans la lettre sous forme d’URL `data:` Markdown standard, réduites pour
  tenir dans une lettre, puisque Bitmessage n’a pas de pièces jointes. Le lecteur les affiche, ainsi
  que les images intégrées de PyBitmessage ; seuls PNG, JPEG, GIF et WebP sont chargés. Les autres
  fichiers voyagent entiers de la même façon, comme un lien de référence dont l’URL `data:` nomme
  le fichier (`[report.pdf][file1]` et `[file1]: data:application/pdf;name=report.pdf;base64,...`),
  si bien qu’une lettre contient environ 190 Ko de fichier. Une réponse nomme les fichiers de la
  lettre à laquelle elle répond ; un transfert les emporte.
  Les messages s’affichent avec un document Markdown sûr qui ne charge ni fichiers locaux ni images
  distantes. L’apparence suit par défaut le thème de couleurs du système et peut être réglée sur
  clair ou sombre.
- Interface en anglais, allemand, espagnol, français, portugais du Brésil, chinois simplifié et
  traditionnel, japonais, coréen, russe et ukrainien. Elle suit la langue du système, ou choisissez
  une langue dans **Paramètres → Apparence** (pris en compte au redémarrage). Les dates suivent la
  langue choisie.
- Nombre de pairs, mode hors ligne, redémarrage du nœud, et une page **Paramètres** dans la fenêtre
  principale (la roue dentée de la barre latérale, ou **Fichier → Paramètres…**) avec les sections
  Réseau (pair supplémentaire, proxy SOCKS5, connexions entrantes, port du routeur), Stockage,
  Envoi, Apparence, Notifications, Nickbots, API et IA et Sécurité ; conservation configurable du
  cache réseau, documents récents et sauvegarde combinée.

La remise distingue **en file d’attente → demande de la clé → préparation de l’accusé → preuve de
travail → attente des pairs → attente de confirmation → confirmé**. Les diffusions et les messages
de canal peuvent se terminer comme **publié**, sans accusé d’un destinataire.
Une offre aux pairs ne prouve pas que chaque pair ou le destinataire final l’a reçue.

## Compiler et tester

Prérequis : CMake 3.22+, C++20, Qt 6.8+ (Core, Gui, Widgets, Network, Multimedia, Test), OpenSSL,
libsodium, SQLCipher, pkg-config, Ninja.
Python 3 exécute les tests du relais en boucle locale. Autoconf, Automake, make et Tcl sont
nécessaires pour compiler depuis les sources les dépendances de stockage épinglées.

```sh
scripts/build-dependencies.sh /absolute/scratch /absolute/deps
export PKG_CONFIG_PATH=/absolute/deps/lib/pkgconfig
cmake -S . -B build -G Ninja \
  -DCMAKE_PREFIX_PATH=/absolute/Qt/6.8.3/macos \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

Sous Linux, utilisez le répertoire `gcc_64` de votre installation de Qt. La cible de l’exécutable
est `ynotbit` ; macOS produit `ynotbit.app`. Les tests utilisent des documents temporaires et des
pairs en boucle locale, jamais des messages du réseau public. Les fixtures de protocole
indépendants peuvent être régénérés avec `tests/generate_wire_fixtures.py` à l’aide de Python
cryptography 50.0.1 ; la suite de tests normale n’a pas besoin de ce paquet.

Sous Windows, compilez avec MSVC et Ninja ; obtenez OpenSSL, libsodium et SQLCipher via
[vcpkg](https://github.com/microsoft/vcpkg) (manifeste `vcpkg.json`, triplet `x64-windows`) au
lieu de `build-dependencies.sh`, et passez
`-DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake`. La séquence exacte, vérifiée
en CI sur les trois plateformes, se trouve dans `.github/workflows/release.yml`.

Les traductions se trouvent dans `translations/ynotbit_<lang>.ts` et se modifient avec Qt Linguist
ou n’importe quel éditeur de texte. Après avoir changé des textes visibles dans le code, lancez
`cmake --build build --target update_translations` pour mettre les fichiers à jour ;
`scripts/check-translations.py` (aussi un test) échoue sur les entrées non traduites ou les
marqueurs `%1` cassés. Les messages d’erreur des couches de stockage et de protocole sont
rassemblés par `scripts/update-error-catalog.py`.

Les captures d’écran du README viennent de données de démonstration, pas d’une vraie boîte aux
lettres. Régénérez-les avec `cmake --build build --target readme_screenshots` et
`QT_QPA_PLATFORM=offscreen build/readme_screenshots docs/images` ; les françaises, avec des lettres
de démonstration en français, avec `... docs/images/fr fr`.

Pour empaqueter un build à redistribuer, avec les bibliothèques d’exécution de Qt incluses :

```sh
# macOS
scripts/package-macos.sh /absolute/build /absolute/ynotbit-macos-arm64.zip /absolute/Qt/6.8.3/macos
# Linux — un seul AppImage autonome, construit avec linuxdeploy
scripts/package-linux.sh /absolute/build /absolute/ynotbit-x86_64.AppImage /absolute/Qt/6.8.3/gcc_64
```
```powershell
# Windows
scripts/package-windows.ps1 -BuildDir C:\absolute\build -OutputZip C:\absolute\ynotbit-windows-x86_64.zip `
  -QtBinDir C:\absolute\Qt\6.8.3\msvc2022_64\bin -VcpkgBinDir C:\absolute\build\vcpkg_installed\x64-windows\bin
```

## Documents, données réseau et portabilité

Les documents du coffre et de la boîte aux lettres se trouvent où vous le voulez. Le répertoire du
nœud et du cache est `ynotbit` dans l’emplacement des données d’application de Qt
(`~/.local/share/ynotbit` sous Linux). Les versions antérieures à 0.7.2 le nommaient
`NotbitDesktop/Notbit Desktop` ; le premier lancement d’une version plus récente déplace ce
dossier, et les paramètres, vers les nouveaux noms.
`--data-dir /absolute/path` remplace le dossier du nœud. `--portable` utilise `./notbit-data/node`
relativement au répertoire de lancement. `--offline` démarre sans connexions réseau. Le relais
s’arrête quand l’application se ferme. Le relais accepte les connexions entrantes sur le port 8444
(jamais quand un proxy est défini) et demande au routeur d’ouvrir ce port par UPnP ;
**Paramètres → Réseau** désactive l’un ou l’autre.

La conservation réseau par défaut est de 2 Gio / 90 jours, tenue par le relais dans
`objects.sqlite` dans le dossier du nœud ; changez-la dans **Paramètres → Stockage**.
La conservation locale peut durer au-delà de l’expiration du protocole, ce qui permet un examen
ultérieur après déverrouillage. Supprimer un objet conservé peut empêcher une récupération
ultérieure ; les lettres déjà enregistrées dans la boîte aux lettres ne sont pas touchées. La
preuve de travail tourne sur tous les cœurs du processeur sauf un, et sur le GPU s’il y en a un ;
`YNOTBIT_NO_GPU=1` la laisse au processeur.

## Limites actuelles

Ce logiciel est encore en développement. Les tests locaux couvrent la migration des documents, les
objets malformés, les fixtures de protocole, une vraie preuve de travail, la remise par le
contrôleur, le verrouillage et la réouverture, les actions du bureau et une vraie publication par
un relais en boucle locale. Ce n’est ni un audit de sécurité indépendant ni une certification
d’interopérabilité avec le réseau public. Le verrouillage libère les clés protégées et ferme
l’accès ; rien ne garantit que les copies du texte affiché faites par Qt ou le système soient
effacées de toute la mémoire, du swap, des vidages de plantage ou des captures d’écran.

Le build macOS empaqueté vise **Apple Silicon, macOS 15.6+** et inclut ses dépendances
d’exécution. Il a une signature ad hoc, sans signature Developer ID ni notarisation.
Depuis 0.5.0, le build Windows exécute lui aussi le moteur notbit, grâce à une petite couche
Winsock (`third_party/notbit/src/ntb-win32.c`). Windows n’a pas de signal que l’app puisse envoyer
au nœud pour qu’il s’arrête proprement, si bien que le nœud est terminé à la sortie ; le travail que
le stockage avait mis en file mais pas encore écrit est perdu.
Le téléchargement Linux est un seul AppImage. Le parallélisme processeur configurable n’est pas
implémenté.

`.github/workflows/release.yml` compile, teste et empaquette Linux, macOS et Windows à chaque push
d’une étiquette `v*` (ou lancement manuel), puis joint les trois archives à une release GitHub.

Voir la [vérification](docs/verification.md), l’[architecture](docs/design.md) et les
[mentions des composants tiers](THIRD_PARTY.md). Le code propre à ynotbit est sous licence MIT ;
les composants inclus gardent leurs propres licences.
