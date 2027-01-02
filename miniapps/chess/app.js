(function () {
  var Chess = chessExports.Chess;
  var L = {
    en: {
      title: "Chess",
      whiteTurn: "White to move",
      blackTurn: "Black to move",
      check: " (check)",
      checkmateWhite: "Checkmate — White wins",
      checkmateBlack: "Checkmate — Black wins",
      draw: "Draw",
      resignedWhite: "White resigned — Black wins",
      resignedBlack: "Black resigned — White wins",
      resign: "Resign",
      lastMove: "Last move: ",
      wordsMove: "Chess: ",
      wordsResign: "Chess: resigned"
    },
    de: {
      title: "Schach",
      whiteTurn: "Weiß am Zug",
      blackTurn: "Schwarz am Zug",
      check: " (Schach)",
      checkmateWhite: "Schachmatt — Weiß gewinnt",
      checkmateBlack: "Schachmatt — Schwarz gewinnt",
      draw: "Remis",
      resignedWhite: "Weiß hat aufgegeben — Schwarz gewinnt",
      resignedBlack: "Schwarz hat aufgegeben — Weiß gewinnt",
      resign: "Aufgeben",
      lastMove: "Letzter Zug: ",
      wordsMove: "Schach: ",
      wordsResign: "Schach: aufgegeben"
    },
    es: {
      title: "Ajedrez",
      whiteTurn: "Turno de blancas",
      blackTurn: "Turno de negras",
      check: " (jaque)",
      checkmateWhite: "Jaque mate — ganan las blancas",
      checkmateBlack: "Jaque mate — ganan las negras",
      draw: "Tablas",
      resignedWhite: "Blancas se rindieron — ganan las negras",
      resignedBlack: "Negras se rindieron — ganan las blancas",
      resign: "Rendirse",
      lastMove: "Último movimiento: ",
      wordsMove: "Ajedrez: ",
      wordsResign: "Ajedrez: rendición"
    },
    fr: {
      title: "Échecs",
      whiteTurn: "Aux blancs de jouer",
      blackTurn: "Aux noirs de jouer",
      check: " (échec)",
      checkmateWhite: "Échec et mat — les blancs gagnent",
      checkmateBlack: "Échec et mat — les noirs gagnent",
      draw: "Nulle",
      resignedWhite: "Les blancs abandonnent — les noirs gagnent",
      resignedBlack: "Les noirs abandonnent — les blancs gagnent",
      resign: "Abandonner",
      lastMove: "Dernier coup : ",
      wordsMove: "Échecs : ",
      wordsResign: "Échecs : abandon"
    },
    pt_BR: {
      title: "Xadrez",
      whiteTurn: "Vez das brancas",
      blackTurn: "Vez das pretas",
      check: " (xeque)",
      checkmateWhite: "Xeque-mate — brancas vencem",
      checkmateBlack: "Xeque-mate — pretas vencem",
      draw: "Empate",
      resignedWhite: "Brancas desistiram — pretas vencem",
      resignedBlack: "Pretas desistiram — brancas vencem",
      resign: "Desistir",
      lastMove: "Último lance: ",
      wordsMove: "Xadrez: ",
      wordsResign: "Xadrez: desistência"
    },
    zh_CN: {
      title: "国际象棋",
      whiteTurn: "白方走棋",
      blackTurn: "黑方走棋",
      check: "（将军）",
      checkmateWhite: "将杀 — 白方胜",
      checkmateBlack: "将杀 — 黑方胜",
      draw: "和棋",
      resignedWhite: "白方认输 — 黑方胜",
      resignedBlack: "黑方认输 — 白方胜",
      resign: "认输",
      lastMove: "上一步：",
      wordsMove: "国际象棋：",
      wordsResign: "国际象棋：认输"
    },
    zh_TW: {
      title: "西洋棋",
      whiteTurn: "白方行棋",
      blackTurn: "黑方行棋",
      check: "（將軍）",
      checkmateWhite: "將殺 — 白方勝",
      checkmateBlack: "將殺 — 黑方勝",
      draw: "和棋",
      resignedWhite: "白方認輸 — 黑方勝",
      resignedBlack: "黑方認輸 — 白方勝",
      resign: "認輸",
      lastMove: "上一步：",
      wordsMove: "西洋棋：",
      wordsResign: "西洋棋：認輸"
    },
    ja: {
      title: "チェス",
      whiteTurn: "白の手番",
      blackTurn: "黒の手番",
      check: "（チェック）",
      checkmateWhite: "チェックメイト — 白の勝ち",
      checkmateBlack: "チェックメイト — 黒の勝ち",
      draw: "引き分け",
      resignedWhite: "白が投了 — 黒の勝ち",
      resignedBlack: "黒が投了 — 白の勝ち",
      resign: "投了",
      lastMove: "直前の手: ",
      wordsMove: "チェス: ",
      wordsResign: "チェス: 投了"
    },
    ko: {
      title: "체스",
      whiteTurn: "백 차례",
      blackTurn: "흑 차례",
      check: " (체크)",
      checkmateWhite: "체크메이트 — 백 승리",
      checkmateBlack: "체크메이트 — 흑 승리",
      draw: "무승부",
      resignedWhite: "백 기권 — 흑 승리",
      resignedBlack: "흑 기권 — 백 승리",
      resign: "기권",
      lastMove: "마지막 수: ",
      wordsMove: "체스: ",
      wordsResign: "체스: 기권"
    },
    ru: {
      title: "Шахматы",
      whiteTurn: "Ход белых",
      blackTurn: "Ход чёрных",
      check: " (шах)",
      checkmateWhite: "Мат — победа белых",
      checkmateBlack: "Мат — победа чёрных",
      draw: "Ничья",
      resignedWhite: "Белые сдались — победа чёрных",
      resignedBlack: "Чёрные сдались — победа белых",
      resign: "Сдаться",
      lastMove: "Последний ход: ",
      wordsMove: "Шахматы: ",
      wordsResign: "Шахматы: сдача"
    },
    uk: {
      title: "Шахи",
      whiteTurn: "Хід білих",
      blackTurn: "Хід чорних",
      check: " (шах)",
      checkmateWhite: "Мат — перемога білих",
      checkmateBlack: "Мат — перемога чорних",
      draw: "Нічия",
      resignedWhite: "Білі здалися — перемога чорних",
      resignedBlack: "Чорні здалися — перемога білих",
      resign: "Здатися",
      lastMove: "Останній хід: ",
      wordsMove: "Шахи: ",
      wordsResign: "Шахи: здача"
    }
  };

  function tr(key) {
    var lang = ynotbit.lang || "en";
    var table = L[lang] || L[lang.split("_")[0]] || L.en;
    return table[key] || L.en[key] || key;
  }

  var FILES = ["a", "b", "c", "d", "e", "f", "g", "h"];
  var game = new Chess();
  var selected = null;
  var lastMove = null; // { from, to, san }
  var resigned = null; // 'w' or 'b'

  function myColor() {
    if (!ynotbit.me) return null;
    return ynotbit.me.address === ynotbit.instance.from ? "w" : "b";
  }

  function colorOfSender(addr) {
    return addr === ynotbit.instance.from ? "w" : "b";
  }

  function indexToSquare(idx) {
    var col = idx % 8;
    var row = Math.floor(idx / 8);
    return FILES[col] + String(8 - row);
  }

  function statusLine() {
    if (resigned === "w") return tr("resignedWhite");
    if (resigned === "b") return tr("resignedBlack");
    if (game.isCheckmate()) {
      return game.turn() === "w" ? tr("checkmateBlack") : tr("checkmateWhite");
    }
    if (game.isDraw()) return tr("draw");
    var base = game.turn() === "w" ? tr("whiteTurn") : tr("blackTurn");
    if (game.isCheck()) base += tr("check");
    return base;
  }

  function draw() {
    var targets = {};
    if (selected) {
      var legal = game.moves({ square: selected, verbose: true });
      for (var k = 0; k < legal.length; ++k) targets[legal[k].to] = true;
    }

    var board = game.board();
    var cells = [];
    var active = !resigned && !game.isGameOver();
    for (var r = 0; r < 8; ++r) {
      for (var c = 0; c < 8; ++c) {
        var sq = FILES[c] + String(8 - r);
        var piece = board[r][c];
        var isLight = (r + c) % 2 === 0;
        var mark =
          sq === selected ||
          Boolean(targets[sq]) ||
          (lastMove !== null && (sq === lastMove.from || sq === lastMove.to));
        var cell = {
          bg: isLight ? "light" : "dark",
          mark: mark,
          tap: active
        };
        if (piece) {
          cell.img = "asset:pieces/" + piece.color + piece.type + ".png";
        }
        cells.push(cell);
      }
    }

    var header = "**" + tr("title") + "** — " + statusLine();
    if (lastMove) header += " · " + tr("lastMove") + lastMove.san;

    var blocks = [
      { type: "text", text: header },
      { type: "board", id: "board", cols: 8, rows: 8, cells: cells }
    ];
    if (active) {
      blocks.push({ type: "button", id: "resign", text: tr("resign"), style: "danger" });
    }
    ynotbit.render({
      v: 1,
      id: "chess-board",
      blocks: blocks
    });
  }

  ynotbit.onUpdate(function (u) {
    if (!u || !u.payload || typeof u.payload !== "object" || resigned || game.isGameOver()) return;
    var p = u.payload;
    var senderColor = colorOfSender(u.from);
    if (p.type === "resign") {
      resigned = senderColor;
      selected = null;
      draw();
      return;
    }
    if (p.type === "move" && senderColor === game.turn()) {
      try {
        var mv = game.move({
          from: String(p.from || ""),
          to: String(p.to || ""),
          promotion: String(p.promotion || "q")
        });
        if (mv) {
          lastMove = { from: mv.from, to: mv.to, san: mv.san };
          selected = null;
          draw();
        }
      } catch (e) {
        // Ignore illegal moves from either peer.
      }
    }
  });

  ynotbit.onEvent(function (ev) {
    if (!ev || resigned || game.isGameOver()) return;
    var mine = myColor();
    if (!mine) return;

    if (ev.type === "button" && ev.id === "resign") {
      ynotbit.send({ type: "resign" }, tr("wordsResign"));
      return;
    }

    if (ev.type === "board" && ev.id === "board" && typeof ev.cell === "number") {
      if (game.turn() !== mine) return;
      var sq = indexToSquare(ev.cell);
      var piece = game.get(sq);

      if (selected) {
        if (sq === selected) {
          selected = null;
          draw();
          return;
        }
        var legal = game.moves({ square: selected, verbose: true });
        for (var i = 0; i < legal.length; ++i) {
          if (legal[i].to === sq) {
            var fromSq = selected;
            selected = null;
            ynotbit.send(
              { type: "move", from: fromSq, to: sq, promotion: "q" },
              tr("wordsMove") + fromSq + "→" + sq
            );
            return;
          }
        }
      }

      if (piece && piece.color === mine) {
        selected = sq;
        draw();
      } else if (selected) {
        selected = null;
        draw();
      }
    }
  });

  draw();
})();
