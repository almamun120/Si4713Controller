// ============================================================
// youtube_rds_watcher.js
// ------------------------------------------------------------
// Paste this into the browser DevTools Console while on a
// youtube.com/watch page. It watches the current video's title
// and pushes it to your local rds_http_server.py as the RDS
// message, so "now playing" on the radio follows what's playing
// in the tab.
//
// STATION NAME
//   Not hardcoded. The first time you run this in a given browser
//   it asks (via a prompt()) for a station name, or you can leave
//   it blank to never touch the station at all - only &message=...
//   gets sent in that case. Your answer is remembered in
//   localStorage so you won't be asked again on reload. Change it
//   anytime from the console with:
//     __rdsSetStation('NAME')   // set/replace it
//     __rdsSetStation('')       // clear it (stop sending station)
//
// ENGLISH-ONLY TITLES
//   RDS RadioText is plain ASCII, so before sending, the title is
//   filtered WORD-by-word (not character-by-character) so you never
//   get a broken fragment like "café" -> "caf". Common "smart"
//   punctuation (curly quotes, em/en dashes, ellipsis) is normalized
//   to plain ASCII first so it doesn't needlessly knock out an
//   otherwise-English word; any word that still contains a non-ASCII
//   character (Japanese, Korean, Arabic, Cyrillic, emoji, etc.) is
//   dropped whole. If nothing English-readable is left after that,
//   the title is skipped entirely (logged as a warning) rather than
//   sending an empty message.
//
// HOW TO USE
//   1. Start rds_http_server.py first:
//        python rds_http_server.py --serial-port COM6 --cycle-interval 15
//   2. Open a youtube.com/watch?v=... page (or any tab, but the
//      title lookup below is written for the watch page).
//   3. Open DevTools (F12) -> Console tab.
//   4. Paste this whole script in and press Enter.
//   5. Answer the station-name prompt (or leave it blank).
//   6. Watch the console for "[RDS] Sent: ..." lines as you change
//      videos. Run  __rdsWatcherStop()  in the console to stop it.
//
// WHY IT NEEDS THE SERVER'S CORS HEADER
//   youtube.com and localhost:8000 are different origins, so the
//   browser normally blocks reading the response of a cross-origin
//   fetch(). rds_http_server.py sends
//     Access-Control-Allow-Origin: *
//   on every response specifically so this script can call it
//   directly - if you're running an older copy of the server
//   without that header, re-download it or the fetch below will
//   fail (falls back to a fire-and-forget request either way, see
//   sendTitleToRDS()).
//
// NOTE ON "https page calling http://localhost"
//   Some browsers apply extra restrictions (mixed content / Private
//   Network Access) to a secure page (https://youtube.com) calling
//   an insecure local server (http://localhost:8000). Chrome
//   generally exempts plain localhost/127.0.0.1 targets from mixed-
//   content blocking, but if you see the fetch fail in the console
//   with a network/CORS error rather than a clean HTTP response,
//   this is the most likely cause - try 127.0.0.1 instead of
//   localhost in RDS_SERVER below, or check chrome://flags for
//   "Block insecure private network requests".
// ============================================================

(function () {
  // ---- configure these -------------------------------------------------
  const RDS_SERVER = "http://localhost:8000"; // rds_http_server.py address
  const POLL_INTERVAL_MS = 5000;              // fallback poll rate
  const STATION_STORAGE_KEY = "rdsWatcherStationName";
  // ------------------------------------------------------------------------

  // Station name is NOT hardcoded. On first run in this browser it asks
  // once (via prompt()) and remembers the answer in localStorage, so you
  // aren't editing the script or re-typing it on every page reload.
  // Leave the prompt blank to skip setting a station entirely - the
  // watcher will then only ever send &message=..., never touching
  // whatever station name is already set on the receiver.
  function getStationName() {
    let stored = localStorage.getItem(STATION_STORAGE_KEY);
    if (stored === null) {
      const answer = prompt(
        "RDS station name to send (max 8 chars). Leave blank to never set the station:",
        ""
      );
      stored = (answer || "").trim();
      localStorage.setItem(STATION_STORAGE_KEY, stored);
    }
    return stored;
  }

  let stationName = getStationName();

  let lastSentTitle = null;

  function getCurrentVideoTitle() {
    // Primary: the actual title element on the watch page (works across
    // most current YouTube layouts).
    const el =
      document.querySelector("h1.ytd-watch-metadata yt-formatted-string") ||
      document.querySelector("#title h1 yt-formatted-string") ||
      document.querySelector(".title.ytd-video-primary-info-renderer");
    if (el && el.textContent.trim()) return el.textContent.trim();

    // Fallback: the tab title is usually "Video Title - YouTube".
    const fromDocTitle = document.title.replace(/\s*-\s*YouTube\s*$/, "").trim();
    return fromDocTitle || null;
  }

  // RDS RadioText (and this chip/sketch's protocol) is plain ASCII -
  // titles with non-English scripts (Japanese, Korean, Arabic, Cyrillic,
  // emoji, etc.) either can't be displayed by the RDS receiver or will
  // corrupt the buffer.
  //
  // Filtering char-by-char (dropping just the offending characters) would
  // leave broken word fragments behind, e.g. "café" -> "caf" or
  // "Pokémon" -> "Pokmon". Instead this filters WORD-by-word: first it
  // normalizes common "smart" punctuation (curly quotes, em/en dashes,
  // ellipsis) to their plain-ASCII equivalents so those don't needlessly
  // knock out an otherwise-English word, then it drops any whole word
  // that still contains a non-ASCII character rather than mangling it.
  function normalizeSmartPunctuation(text) {
    return text
      .replace(/[\u2018\u2019\u02BC]/g, "'")   // curly single quotes / apostrophe
      .replace(/[\u201C\u201D]/g, '"')          // curly double quotes
      .replace(/[\u2013\u2014]/g, "-")          // en dash / em dash
      .replace(/\u2026/g, "...");               // ellipsis character
  }

  function extractEnglishOnly(rawTitle) {
    if (!rawTitle) return "";
    const normalized = normalizeSmartPunctuation(rawTitle);
    const words = normalized.split(/\s+/).filter(Boolean);
    const englishWords = words.filter((w) => /^[\x21-\x7E]+$/.test(w)); // whole word must be printable ASCII (no spaces to worry about, already split)
    return englishWords.join(" ").trim();
  }

  async function sendTitleToRDS(title) {
    let url = `${RDS_SERVER}/set?message=${encodeURIComponent(title)}`;
    if (stationName) {
      url += `&station=${encodeURIComponent(stationName)}`;
    }
    try {
      const res = await fetch(url, { mode: "cors" });
      if (res.ok) {
        console.log("[RDS] Sent:", title);
      } else {
        console.warn("[RDS] Server responded with status", res.status);
      }
    } catch (err) {
      // Likely CORS/mixed-content/server-not-running. Try a fire-and-
      // forget request as a last resort - we can't read the response
      // in 'no-cors' mode, but the request may still reach the server.
      console.warn("[RDS] fetch() failed, retrying no-cors (fire-and-forget):", err);
      fetch(url, { mode: "no-cors" }).catch(() => {
        console.error("[RDS] Could not reach", RDS_SERVER, "- is rds_http_server.py running?");
      });
    }
  }

  function checkAndSend() {
    const rawTitle = getCurrentVideoTitle();
    if (!rawTitle) return;

    const title = extractEnglishOnly(rawTitle);
    if (!title) {
      console.warn("[RDS] Title has no English/ASCII text after filtering, skipping:", rawTitle);
      return;
    }

    if (title !== lastSentTitle) {
      lastSentTitle = title;
      sendTitleToRDS(title);
    }
  }

  // YouTube is a single-page app - navigating to a new video doesn't
  // reload the page, it fires this custom event instead. Listening for
  // it catches title changes immediately rather than waiting for the
  // next poll tick.
  document.addEventListener("yt-navigate-finish", () => {
    // Give the DOM/title a moment to actually update after navigation.
    setTimeout(checkAndSend, 500);
  });

  // Poll as a fallback in case the event above doesn't fire in your
  // browser/YouTube version, or the title element changes without a
  // full navigation event (e.g. autoplay moving to the next video).
  checkAndSend();
  const intervalId = setInterval(checkAndSend, POLL_INTERVAL_MS);

  window.__rdsWatcherStop = () => {
    clearInterval(intervalId);
    console.log("[RDS] Watcher stopped.");
  };

  window.__rdsSetStation = (name) => {
    stationName = (name || "").trim();
    localStorage.setItem(STATION_STORAGE_KEY, stationName);
    console.log(
      stationName
        ? `[RDS] Station name set to "${stationName}" (saved for next time).`
        : "[RDS] Station name cleared - watcher will no longer touch the station."
    );
  };

  console.log(
    `[RDS] Watching YouTube title -> ${RDS_SERVER} (polling every ${POLL_INTERVAL_MS / 1000}s). ` +
      `Station: ${stationName || "(not set)"}. ` +
      "Run __rdsWatcherStop() to stop, or __rdsSetStation('NAME') to change the station."
  );
})();
