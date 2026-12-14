// The live view of GET /v1/events. A browser's EventSource cannot send headers, so the key goes in
// the request's query, as the API allows for this route: such a request is not kept in the
// browser's history, and the app's activity list notes paths only. The key is kept nowhere else.
// What events carry was written by other people (subjects, chats): it is shown as text only.
(function () {
  "use strict";
  const kept = 200;
  const key = document.getElementById("key");
  const types = document.getElementById("types");
  const start = document.getElementById("start");
  const stop = document.getElementById("stop");
  const clear = document.getElementById("clear");
  const status = document.getElementById("status");
  const list = document.getElementById("events");
  let source = null;

  function say(text) {
    status.textContent = text;
  }

  function show(message) {
    let event = null;
    try {
      event = JSON.parse(message.data);
    } catch (e) {
      event = null;
    }
    const item = document.createElement("li");
    const head = document.createElement("div");
    head.className = "event-head";
    const name = document.createElement("strong");
    name.textContent = event && event.type ? event.type : "message";
    const when = document.createElement("span");
    when.textContent = event && event.time ? event.time : "";
    head.append(name, when);
    const body = document.createElement("pre");
    body.textContent = event ? JSON.stringify(event, null, 2) : message.data;
    item.append(head, body);
    list.prepend(item);
    while (list.children.length > kept)
      list.lastElementChild.remove();
  }

  function halt() {
    if (source) {
      source.close();
      source = null;
    }
    start.disabled = false;
    stop.disabled = true;
  }

  function listen() {
    const token = key.value.trim();
    if (!token) {
      say("Give a key that may read: Settings → API & AI → New key…");
      key.focus();
      return;
    }
    halt();
    const query = new URLSearchParams({ token: token });
    const wanted = types.value.replace(/\s+/g, "");
    if (wanted)
      query.set("types", wanted);
    source = new EventSource("/v1/events?" + query.toString());
    start.disabled = true;
    stop.disabled = false;
    say("Connecting…");
    source.onopen = function () {
      say("Listening. The newest event is on top.");
    };
    source.onmessage = show;
    source.onerror = function () {
      if (source && source.readyState === EventSource.CLOSED) {
        say("Could not listen: check the key (it needs read) and that the REST API is on.");
        halt();
      } else {
        say("Reconnecting… The events missed meanwhile come first.");
      }
    };
  }

  start.addEventListener("click", listen);
  stop.addEventListener("click", function () {
    halt();
    say("Stopped.");
  });
  clear.addEventListener("click", function () {
    list.replaceChildren();
  });
  for (const field of [key, types])
    field.addEventListener("keydown", function (e) {
      if (e.key === "Enter")
        listen();
    });
})();
