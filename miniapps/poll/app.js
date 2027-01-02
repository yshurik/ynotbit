(function () {
  var L = {
    en: {
      title: "Poll",
      setupPrompt: "Create a poll for this conversation.",
      question: "Question",
      options: "Options (one per line, 2 to 6)",
      create: "Create poll",
      waiting: "Waiting for the poll creator to set the question…",
      choose: "Your choice",
      vote: "Vote",
      votesTotal: "Total votes: ",
      wordsCreate: "Created a poll: ",
      wordsVote: "Voted: "
    },
    de: {
      title: "Umfrage",
      setupPrompt: "Erstellen Sie eine Umfrage für diese Unterhaltung.",
      question: "Frage",
      options: "Optionen (eine pro Zeile, 2 bis 6)",
      create: "Umfrage erstellen",
      waiting: "Warten auf die Frage des Erstellers…",
      choose: "Ihre Wahl",
      vote: "Abstimmen",
      votesTotal: "Stimmen insgesamt: ",
      wordsCreate: "Umfrage erstellt: ",
      wordsVote: "Abgestimmt: "
    },
    es: {
      title: "Encuesta",
      setupPrompt: "Crea una encuesta para esta conversación.",
      question: "Pregunta",
      options: "Opciones (una por línea, de 2 a 6)",
      create: "Crear encuesta",
      waiting: "Esperando a que el creador defina la pregunta…",
      choose: "Tu elección",
      vote: "Votar",
      votesTotal: "Votos totales: ",
      wordsCreate: "Encuesta creada: ",
      wordsVote: "Votó: "
    },
    fr: {
      title: "Sondage",
      setupPrompt: "Créez un sondage pour cette conversation.",
      question: "Question",
      options: "Options (une par ligne, de 2 à 6)",
      create: "Créer le sondage",
      waiting: "En attente de la question du créateur…",
      choose: "Votre choix",
      vote: "Voter",
      votesTotal: "Total des votes : ",
      wordsCreate: "Sondage créé : ",
      wordsVote: "A voté : "
    },
    pt_BR: {
      title: "Enquete",
      setupPrompt: "Crie uma enquete para esta conversa.",
      question: "Pergunta",
      options: "Opções (uma por linha, de 2 a 6)",
      create: "Criar enquete",
      waiting: "Aguardando o criador definir a pergunta…",
      choose: "Sua escolha",
      vote: "Votar",
      votesTotal: "Total de votos: ",
      wordsCreate: "Enquete criada: ",
      wordsVote: "Votou: "
    },
    zh_CN: {
      title: "投票",
      setupPrompt: "为此对话创建一个投票。",
      question: "问题",
      options: "选项（每行一个，2 到 6 项）",
      create: "创建投票",
      waiting: "等待发起人设置问题…",
      choose: "你的选择",
      vote: "投票",
      votesTotal: "总票数：",
      wordsCreate: "创建了投票：",
      wordsVote: "已投票："
    },
    zh_TW: {
      title: "投票",
      setupPrompt: "為此對話建立一個投票。",
      question: "問題",
      options: "選項（每行一個，2 至 6 項）",
      create: "建立投票",
      waiting: "等待發起人設定問題…",
      choose: "你的選擇",
      vote: "投票",
      votesTotal: "總票數：",
      wordsCreate: "建立了投票：",
      wordsVote: "已投票："
    },
    ja: {
      title: "投票",
      setupPrompt: "この会話の投票を作成します。",
      question: "質問",
      options: "選択肢（1行に1つ、2〜6個）",
      create: "投票を作成",
      waiting: "作成者が質問を設定するのを待っています…",
      choose: "あなたの選択",
      vote: "投票する",
      votesTotal: "合計票数: ",
      wordsCreate: "投票を作成しました: ",
      wordsVote: "投票しました: "
    },
    ko: {
      title: "투표",
      setupPrompt: "이 대화에 투표를 만드세요.",
      question: "질문",
      options: "선택지 (한 줄에 하나씩, 2~6개)",
      create: "투표 만들기",
      waiting: "작성자가 질문을 설정하기를 기다리는 중…",
      choose: "내 선택",
      vote: "투표",
      votesTotal: "총 투표수: ",
      wordsCreate: "투표를 만들었습니다: ",
      wordsVote: "투표함: "
    },
    ru: {
      title: "Опрос",
      setupPrompt: "Создайте опрос для этой беседы.",
      question: "Вопрос",
      options: "Варианты (по одному на строку, от 2 до 6)",
      create: "Создать опрос",
      waiting: "Ожидание вопроса от создателя опроса…",
      choose: "Ваш выбор",
      vote: "Голосовать",
      votesTotal: "Всего голосов: ",
      wordsCreate: "Создан опрос: ",
      wordsVote: "Голос: "
    },
    uk: {
      title: "Опитування",
      setupPrompt: "Створіть опитування для цієї бесіди.",
      question: "Питання",
      options: "Варіанти (по одному в рядку, від 2 до 6)",
      create: "Створити опитування",
      waiting: "Очікування питання від автора опитування…",
      choose: "Ваш вибір",
      vote: "Голосувати",
      votesTotal: "Усього голосів: ",
      wordsCreate: "Створено опитування: ",
      wordsVote: "Голос: "
    }
  };

  function tr(key) {
    var lang = ynotbit.lang || "en";
    var table = L[lang] || L[lang.split("_")[0]] || L.en;
    return table[key] || L.en[key] || key;
  }

  var poll = null; // { question: string, options: [{id, text}] }
  var votes = {};  // address -> optionId

  function isCreator() {
    return ynotbit.me && ynotbit.me.address === ynotbit.instance.from;
  }

  function draw() {
    if (!poll) {
      if (isCreator()) {
        ynotbit.render({
          v: 1,
          id: "poll-setup",
          blocks: [
            { type: "text", text: "**" + tr("title") + "** — " + tr("setupPrompt") },
            { type: "field", id: "question", label: tr("question"), lines: 1, max: 200 },
            { type: "field", id: "options", label: tr("options"), lines: 4, max: 600 },
            { type: "button", id: "create", text: tr("create"), style: "primary" }
          ]
        });
      } else {
        ynotbit.render({
          v: 1,
          id: "poll-wait",
          blocks: [{ type: "text", text: tr("waiting") }]
        });
      }
      return;
    }

    var counts = {};
    var i;
    for (i = 0; i < poll.options.length; ++i) counts[poll.options[i].id] = 0;
    var total = 0;
    var addrs = Object.keys(votes);
    for (i = 0; i < addrs.length; ++i) {
      var oid = votes[addrs[i]];
      if (Object.prototype.hasOwnProperty.call(counts, oid)) {
        counts[oid] += 1;
        total += 1;
      }
    }

    var blocks = [{ type: "text", text: "**" + poll.question + "**" }];
    for (i = 0; i < poll.options.length; ++i) {
      var opt = poll.options[i];
      var c = counts[opt.id];
      var pct = total > 0 ? Math.round((c * 100) / total) : 0;
      blocks.push({
        type: "bar",
        label: opt.text + " — " + c + " (" + pct + "%)",
        value: c,
        max: total > 0 ? total : 1
      });
    }
    blocks.push({ type: "text", text: tr("votesTotal") + total });
    blocks.push({
      type: "choice",
      id: "pick",
      label: tr("choose"),
      options: poll.options,
      value: poll.options.length > 0 ? poll.options[0].id : ""
    });
    blocks.push({ type: "button", id: "vote", text: tr("vote"), style: "primary" });

    ynotbit.render({
      v: 1,
      id: "poll-active",
      blocks: blocks
    });
  }

  ynotbit.onUpdate(function (u) {
    if (!u || !u.payload || typeof u.payload !== "object") return;
    var p = u.payload;
    if (p.type === "setup" && !poll && u.from === ynotbit.instance.from) {
      if (typeof p.question === "string" && Array.isArray(p.options) && p.options.length >= 2) {
        var clean = [];
        for (var i = 0; i < p.options.length && i < 6; ++i) {
          var t = String(p.options[i] || "").trim();
          if (t.length > 0) clean.push({ id: "o" + (clean.length + 1), text: t });
        }
        if (clean.length >= 2) {
          poll = { question: p.question.trim(), options: clean };
        }
      }
      draw();
      return;
    }
    if (p.type === "vote" && typeof p.option === "string") {
      if (!poll) {
        votes[u.from] = p.option;
        return;
      }
      for (var j = 0; j < poll.options.length; ++j) {
        if (poll.options[j].id === p.option) {
          votes[u.from] = p.option;
          break;
        }
      }
      draw();
    }
  });

  ynotbit.onEvent(function (ev) {
    if (!ev || ev.type !== "button") return;
    if (ev.id === "create" && !poll && isCreator()) {
      var q = String((ev.values && ev.values.question) || "").trim();
      var raw = String((ev.values && ev.values.options) || "");
      var lines = raw.split(/\r?\n/);
      var opts = [];
      for (var i = 0; i < lines.length && opts.length < 6; ++i) {
        var s = lines[i].trim();
        if (s.length > 0) opts.push(s);
      }
      if (q.length === 0 || opts.length < 2) return;
      ynotbit.send({ type: "setup", question: q, options: opts }, tr("wordsCreate") + q);
      return;
    }
    if (ev.id === "vote" && poll) {
      var pick = String((ev.values && ev.values.pick) || "");
      var label = "";
      for (var j = 0; j < poll.options.length; ++j) {
        if (poll.options[j].id === pick) {
          label = poll.options[j].text;
          break;
        }
      }
      if (!label) return;
      ynotbit.send({ type: "vote", option: pick }, tr("wordsVote") + label);
    }
  });

  draw();
})();
