# File attachments: implementation plan

**Goal:** letters and Feed posts carry files of any type, the way they already carry pictures:
attach from a menu or a button, drop files on the editor, and save (or drag out) what a letter
carries.

**Request (2026-12-13):** "same as we implemented adding images to message - we need to do generic
attachments - any type of files. Drag-and-drop, download attachments etc about uiux. Make a plan
first then implement it, no need confirmations just go."

**Branch:** `feature/attachments` from main `b6641a5`.

## Decisions

1. **Wire format, the Markdown way pictures already use.** Bitmessage has no attachments, so a
   file travels in the text as a reference link and a definition at the end of the letter:

       Here is the report:

       [report.pdf][file1]

       [img1]: data:image/png;base64,...
       [file1]: data:application/pdf;name=report.pdf;base64,JVBERi0...

   The link text is what a reader sees (the file name, Markdown-escaped). The `name=` parameter
   of the data: URL (RFC 2397, value percent-encoded) is the name to save under, so the
   definition line is self-describing. A client without attachments (PyBitmessage) shows the
   name and one long line at the bottom, as it does for pictures. Reading also takes inline
   links, `[x](data:...)`, and definitions resolve across quote levels, as pictures do.
2. **No compression, no separate per-file cap.** A file fits whole in the room the letter has
   left (about 190 KB of file in an empty letter: base64 takes 4/3 of it) or it is refused with
   a sentence that names the file, its size and the room left. The size meter already counts it.
3. **One inline object for both the editor and the reader.** An attachment is a single
   character in the text document, a custom text object (`QTextObjectInterface`, object type
   `kFileObject`) drawn as a chip: a file icon, the name (elided in the middle, so the extension
   stays), the size in grey. Its char format holds the data: URL and the label. Pictures are
   inline objects too, so the editor model stays one kind of thing: a chip can be typed around,
   deleted with Backspace, undone. The reader, the letter window and the Feed get chips with no
   layout work: they are part of the document, measured by its layout.
4. **Reading.** In the rendered letter a chip is a link (`ynotbit-file:<n>`): click it to save
   (a Save dialog in Downloads, the file's name proposed), right-click for "Save attachment...",
   or drag it out to the Finder / Explorer / desktop (the file is written to a private temp
   folder first, deleted when the app quits). Only the reader's rendering adds the link: in the
   editor a chip carries no anchor, or text typed after it would inherit the link.
5. **Downloaded files are marked as such.** A saved or dragged-out file gets the system's
   "from the Internet" mark (macOS `com.apple.quarantine`, Windows `Zone.Identifier`), so the
   system asks before running a program a stranger sent.
6. **Writing.** Composer: "Attach file..." in the + menu; the post box: a paperclip button
   beside the picture button; both editors: "Attach file..." in the right-click menu and the
   paragraph menu. The file dialog takes several files, starts in the folder used last this
   session, else Documents. Dropping files on the editor: a picture goes in as a picture (as
   now), any other file as an attachment; dropping on the rest of the composer window or on the
   post box attaches at the caret. A folder is refused with a sentence. "Attach file..." takes
   a picture as a file too (its original bytes), which is how to send a photo unshrunk.
7. **Replies drop the files, forwards keep them.** A reply quotes "📎 report.pdf" in place of
   each file (as mail clients leave attachments out of replies, and a quoted file would fill the
   reply's room); Forward carries them. Pictures stay as they are in both.
8. **Detection.** A letter with a `[x]: data:` definition opens in the Markdown view.

## Tasks (TDD: each test written and seen failing first)

1. **Format** (`letter_document.*`, `tests/letter_document_tests.cpp`): `fileDataUrl`,
   `parseFileDataUrl` (name, type, bytes), the chip format (`kFileObject`, URL and label
   properties), the writer (`[label][fileN]`, deduplicated definitions after the pictures'), the
   reader (references, inline links, quote levels, labels with Markdown characters), and
   `withoutFiles` for replies. Tests: round trips, escaping, a name with `;`, `,` and Unicode,
   two chips of one file, a quoted reference, an inline link, `withoutFiles`.
2. **Chip drawing and reading** (`letter_render.*`): the object handler registered by every
   `SafeDocument`, links and tooltips added by `renderMarkdown`, `looksLikeMarkdown` for
   definitions, `saveLetterFile` (dialog, `QSaveFile`, mark), the context menu and the drag
   out of `LetterView`. Tests (desktop): the reader shows a chip and no base64; clicking it saves
   the same bytes under the proposed name; the saved file has the mark (macOS, Windows); the
   drag data is one local file with the bytes.
3. **Attaching** (`markdown_edit.*`, composer in `desktop_window.cpp`, `post_box.*`): `attachFile`
   with its results (attached, unreadable, folder, no room), `chooseAttachments`, `dropFiles`, the
   menus, the + menu action, the post box button, drops on the composer window and the post box.
   Tests (desktop): attach from the + menu (dialog answered), the saved draft's Markdown, a drop
   of a picture and a PDF, a file too large, a folder, the post box button.
4. **Replies and the Feed** (`desktop_window.cpp`, `feed_card.cpp`): reply quotes names only,
   forward keeps the files; a Feed card's chip saves. Tests (desktop).
5. **Icons, translations, README**: `attach` and `file` icons; every new string in the six
   `.ts` files; a README line.

## Review focus

- A name that is all Markdown punctuation, or has `]`, `\`, newlines: the label round-trips and
  the saved name is safe (no path separators, no leading dot tricks, never empty).
- Text typed right after a chip must not become a link or carry the file.
- A letter from another client with a data: link but no `name=`: saved under its label, with an
  extension from its type when the label has none.
- An empty file (0 bytes) attaches and saves.
- The reply of a letter with files fits; the forward of one may not, and the meter says so.
