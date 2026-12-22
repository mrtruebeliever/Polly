var Clay = require('pebble-clay');
// The settings page follows the phone's language: Dutch or English.
var phoneLanguage = (typeof navigator !== 'undefined' && navigator.language) || '';
var clayConfig = /^nl/i.test(phoneLanguage) ? require('./config.nl.json') : require('./config.en.json');
// autoHandleEvents off: Clay's own handlers would open the page a second time
// and send every setting to the watch -- the API keys included -- next to the
// filtered message the webviewclosed handler below sends.
var clay = new Clay(clayConfig, null, { autoHandleEvents: false });
var keys = require('message_keys');
var codec = require('./speech_codec');
var claude = require('./claude');

var SAMPLE_RATE_HZ = 16000;      // what the watch's speaker runs at
var CHUNK_SIZE = 1024;           // must match AUDIO_CHUNK_SIZE in audio_playback.h
var AUDIO_FORMAT_ADPCM_16KHZ = 1; // see audio_playback.h

// Ask-AI: the UP button dictates a question, we ask Google Gemini (free tier)
// for a short answer, then feed that answer through the same Google-TTS speak()
// path. gemini-2.5-flash-lite is on the current free tier (the 2.0 models have
// a free-tier limit of 0 now), is fast, and -- unlike 2.5-flash -- doesn't spend
// the token budget on "thinking" by default. We still pin thinkingBudget to 0
// below so the whole maxOutputTokens budget goes to the spoken answer.
//
// Google only serves the 2.5 models to projects that used them before; a newer key
// gets a 404. Then we switch to 3.5-flash-lite for good. That one thinks minimally
// by default, and may count it towards the limit, hence the wider one.
var GEMINI_BASE = 'https://generativelanguage.googleapis.com/';
var GEMINI_MODEL = 'gemini-2.5-flash-lite';
var GEMINI_MODEL_NEW = 'gemini-3.5-flash-lite';
var AI_MAX_TOKENS = 200;
var AI_MAX_TOKENS_NEW = 400;

var TTS_BASE = 'https://texttospeech.googleapis.com/';
var AI_SYSTEM = 'You are Polly, a parrot voice assistant on a smartwatch. Answer in at most ' +
  '1-2 short spoken sentences. Plain text only -- no markdown, lists, code, or emoji. ' +
  'Be direct and friendly.';

// Codes sent in TTS_ERROR; error_text() in src/c/polly.c words them.
var ERR_NO_SPEECH_KEY = 1;
var ERR_OFFLINE = 2;
var ERR_BAD_RESPONSE = 3;
var ERR_STREAM_FAILED = 4;
var ERR_NO_AI_KEY = 5;
var ERR_REFUSED = 6;
var ERR_BUSY = 7;

function errorForStatus(status) {
  if (status === 429 || status >= 500) { return ERR_BUSY; }
  return status >= 400 ? ERR_REFUSED : ERR_OFFLINE;
}

// Every TRANSCRIPT or QUESTION gets the next number. Replies to an older one are
// dropped, so a question the user stopped cannot speak through the next.
var currentRequest = 0;

// A message can get lost when the watch is briefly busy. Sending it again is safe:
// the watch ignores a chunk it already has.
var SEND_TRIES = 3;

function send(msg, onSent, onFailed) {
  var tries = 0;
  (function attempt() {
    tries++;
    Pebble.sendAppMessage(msg, function () {
      if (onSent) { onSent(); }
    }, function () {
      if (tries < SEND_TRIES) {
        setTimeout(attempt, 100 * tries);
      } else if (onFailed) {
        onFailed();
      }
    });
  })();
}

function sendTtsError(code) {
  streamState = null;
  var msg = {};
  msg[keys.TTS_ERROR] = code;
  send(msg);
}

// --- Outbound: streamed speech -------------------------------------------------

// Credit-based streaming: the watch holds only a small ring buffer and grants us a
// "highest chunk index you may send" (CHUNK_REQUEST) that it raises as it drains
// the ring. We push chunks one by one up to that grant, then wait. This throttles
// delivery to the playback rate and bounds the watch's memory.
//
// The phrase is still growing while it plays: the pieces from splitText() arrive in
// any order and are appended in theirs. Until the last one is in, the total length
// told to the watch is an estimate (it only drives the scrolling of the bubble) and
// a chunk that is not full yet stays here. AUDIO_DONE marks the total as exact.
var streamState = null;

function startStream(texts, cacheKey, persist) {
  var chars = 0;
  for (var i = 0; i < texts.length; i++) { chars += texts[i].length; }
  streamState = {
    texts: texts,
    chars: chars,
    pieces: [],            // PCM per piece, until it is encoded
    encoded: 0,            // pieces encoded so far
    encodedChars: 0,
    codec: { predictor: 0, index: 0 },
    data: new Uint8Array(0),
    announced: false,      // the watch knows the format
    finalSent: false,      // the watch knows the exact total
    sentUpTo: 0,           // next chunk index to send
    grantedMax: -1,        // highest index the watch has granted so far
    sending: false,
    cacheKey: cacheKey,
    persist: persist
  };
  return streamState;
}

function appendData(s, more) {
  var joined = new Uint8Array(s.data.length + more.length);
  joined.set(s.data);
  joined.set(more, s.data.length);
  s.data = joined;
}

function addPiece(s, index, pcm) {
  s.pieces[index] = pcm;
  while (s.encoded < s.texts.length && s.pieces[s.encoded]) {
    appendData(s, codec.adpcmEncode(s.pieces[s.encoded], s.codec));
    s.pieces[s.encoded] = null;
    s.encodedChars += s.texts[s.encoded].length;
    s.encoded++;
  }
  if (s.encoded === s.texts.length) { cacheSpeech(s.cacheKey, s.data, s.persist); }
  pumpStream();
}

function nextMessage(s) {
  var complete = s.encoded === s.texts.length;
  var msg = {};
  if (!s.announced || (complete && !s.finalSent)) {
    if (!s.data.length) { return null; }
    if (!s.announced) { msg[keys.AUDIO_FORMAT] = AUDIO_FORMAT_ADPCM_16KHZ; }
    if (complete) { msg[keys.AUDIO_DONE] = 1; }
    msg[keys.AUDIO_TOTAL_LEN] = complete ? s.data.length
      : Math.round(s.data.length * s.chars / s.encodedChars);
    return { msg: msg, sent: function () { s.announced = true; s.finalSent = complete; } };
  }
  var start = s.sentUpTo * CHUNK_SIZE;
  var end = Math.min(start + CHUNK_SIZE, s.data.length);
  if (s.sentUpTo > s.grantedMax || start >= end || (end - start < CHUNK_SIZE && !complete)) {
    return null;
  }
  msg[keys.AUDIO_CHUNK_INDEX] = s.sentUpTo;
  msg[keys.AUDIO_CHUNK] = Array.prototype.slice.call(s.data.subarray(start, end));
  return { msg: msg, sent: function () { s.sentUpTo++; } };
}

function pumpStream() {
  var s = streamState;
  if (!s || s.sending) { return; }
  var next = nextMessage(s);
  if (!next) { return; }
  s.sending = true;
  send(next.msg, function () {
    s.sending = false;
    next.sent();
    if (streamState === s) { pumpStream(); }
  }, function () {
    if (streamState !== s) { return; }  // superseded mid-send
    console.log('polly: audio send failed');
    sendTtsError(ERR_STREAM_FAILED);
  });
}

// --- Speech cache ---------------------------------------------------------------

// Said before: no need to ask Google again. The last few texts are kept in memory;
// quick phrases also survive a restart of the app.
var CACHE_ENTRIES = 8;
var CACHE_ENTRIES_KEPT = 5;       // one per quick phrase, and "Sent to Claude"
var CACHE_MAX_BYTES = 160 * 1024; // about 20 seconds
var speechCache = [];             // newest first: { key, data }

function cachedSpeech(key) {
  for (var i = 0; i < speechCache.length; i++) {
    if (speechCache[i].key === key) {
      speechCache.unshift(speechCache.splice(i, 1)[0]);
      return speechCache[0].data;
    }
  }
  return null;
}

function loadKeptSpeech() {
  try { return JSON.parse(localStorage.getItem('SPEECH_CACHE')) || []; } catch (e) { return []; }
}

function cacheSpeech(key, data, persist) {
  if (data.length > CACHE_MAX_BYTES) { return; }
  if (!cachedSpeech(key)) {
    speechCache.unshift({ key: key, data: data });
    speechCache.length = Math.min(speechCache.length, CACHE_ENTRIES);
  }
  if (!persist) { return; }
  var kept = loadKeptSpeech().filter(function (entry) { return entry.key !== key; });
  var chars = [];
  // Stored as text, one character per byte, shifted past the control characters.
  for (var i = 0; i < data.length; i++) { chars.push(String.fromCharCode(data[i] + 256)); }
  kept.unshift({ key: key, data: chars.join('') });
  try {
    localStorage.setItem('SPEECH_CACHE', JSON.stringify(kept.slice(0, CACHE_ENTRIES_KEPT)));
  } catch (e) {
    console.log('polly: no room to keep the phrase');
  }
}

loadKeptSpeech().reverse().forEach(function (entry) {
  var data = new Uint8Array(entry.data.length);
  for (var i = 0; i < data.length; i++) { data[i] = entry.data.charCodeAt(i) - 256; }
  speechCache.unshift({ key: entry.key, data: data });
});

// --- Warming up -----------------------------------------------------------------

// Setting up a secure connection takes a few hundred milliseconds on a mobile
// network. The watch announces that text is coming (WARM_UP) when the microphone or
// the phrase menu opens; an empty request then has the connection ready by the time
// it is needed. No key or text is sent, and the reply (a 404) does not matter.
var WARM_UP_AI = 2;               // set when the AI will be asked too
var WARM_UP_INTERVAL_MS = 60000;  // the connection stays open at least this long
var warmedAt = {};

function warmUp(url) {
  var now = Date.now();
  if (warmedAt[url] && now - warmedAt[url] < WARM_UP_INTERVAL_MS) { return; }
  warmedAt[url] = now;
  var xhr = new XMLHttpRequest();
  xhr.open('GET', url);
  xhr.timeout = 10000;
  xhr.onerror = xhr.ontimeout = function () { warmedAt[url] = 0; };
  xhr.send();
}

// --- TTS call -----------------------------------------------------------------

// Google rejects the request with HTTP 400 if voice.languageCode doesn't match
// voice.name's own locale (e.g. name "nl-BE-Wavenet-C" needs languageCode
// "nl-BE", not "nl-NL"). The settings dropdown can't list every locale Google
// has voices for, so when a specific voice name is given, derive the language
// code from its prefix instead of trusting the separate dropdown value.
function languageCodeFromVoiceName(name) {
  var match = name.match(/^([a-zA-Z]{2,3}-[a-zA-Z]{2})/);
  return match ? match[1] : null;
}

function voiceLanguageCode() {
  var voiceName = localStorage.getItem('VOICE_NAME') || '';
  return (voiceName && languageCodeFromVoiceName(voiceName))
    || localStorage.getItem('VOICE_LANG') || 'en-US';
}

// `persist`: keep the sound for next time (quick phrases).
function speak(text, request, persist) {
  var apiKey = localStorage.getItem('TTS_API_KEY') || '';
  if (!apiKey) {
    console.log('polly: no TTS API key configured');
    sendTtsError(ERR_NO_SPEECH_KEY);
    return;
  }

  var voiceName = localStorage.getItem('VOICE_NAME') || '';
  var languageCode = voiceLanguageCode();
  var voice = { languageCode: languageCode };
  if (voiceName) { voice.name = voiceName; }

  var cacheKey = languageCode + '|' + voiceName + '|' + text;
  var known = cachedSpeech(cacheKey);
  var texts = known ? [text] : codec.splitText(text);
  if (!texts.length) {
    sendTtsError(ERR_BAD_RESPONSE);
    return;
  }
  var s = startStream(texts, cacheKey, persist);
  if (known) {
    s.data = known;
    s.encoded = 1;
    s.encodedChars = s.chars;
    pumpStream();
    return;
  }
  var started = Date.now();
  texts.forEach(function (piece, index) {
    // A later piece may be tried twice: Polly is still talking, so there is time.
    synthesize(apiKey, piece, voice, true, index ? 1 : 0, request, function (pcm) {
      if (streamState !== s) { return; }
      console.log('polly: speech ' + (index + 1) + '/' + texts.length + ' after ' + (Date.now() - started) + ' ms');
      addPiece(s, index, pcm);
    });
  });
}

var RETRY_DELAY_MS = 500;

// `profile`: have Google tune the sound for a watch's small speaker. Not every voice
// supports it; those answer 400, and get asked again without.
function synthesize(apiKey, text, voice, profile, retries, request, onPcm) {
  function failed(code) {
    if (retries > 0 && (code === ERR_OFFLINE || code === ERR_BUSY)) {
      setTimeout(function () {
        if (request !== currentRequest) { return; }
        synthesize(apiKey, text, voice, profile, retries - 1, request, onPcm);
      }, RETRY_DELAY_MS);
    } else {
      failRequest(code);
    }
  }

  var audioConfig = { audioEncoding: 'LINEAR16', sampleRateHertz: SAMPLE_RATE_HZ };
  if (profile) { audioConfig.effectsProfileId = ['wearable-class-device']; }

  var xhr = new XMLHttpRequest();
  xhr.open('POST', TTS_BASE + 'v1/text:synthesize?key=' + encodeURIComponent(apiKey));
  xhr.setRequestHeader('Content-Type', 'application/json');
  xhr.timeout = 20000;
  xhr.onload = function () {
    if (request !== currentRequest) { return; }
    if (xhr.status === 400 && profile) {
      synthesize(apiKey, text, voice, false, retries, request, onPcm);
      return;
    }
    if (xhr.status < 200 || xhr.status >= 300) {
      console.log('polly: TTS HTTP ' + xhr.status + ': ' + xhr.responseText);
      failed(errorForStatus(xhr.status));
      return;
    }
    var pcm = null;
    try {
      pcm = codec.stripWavHeader(codec.base64Decode(JSON.parse(xhr.responseText).audioContent));
    } catch (e) {
      console.log('polly: TTS response parse error: ' + e);
    }
    if (!pcm || !pcm.length) {
      failed(ERR_BAD_RESPONSE);
      return;
    }
    onPcm(pcm);
  };
  xhr.onerror = function () { if (request !== currentRequest) { return; } console.log('polly: TTS request failed'); failed(ERR_OFFLINE); };
  xhr.ontimeout = function () { if (request !== currentRequest) { return; } console.log('polly: TTS request timed out'); failed(ERR_OFFLINE); };
  xhr.send(JSON.stringify({ input: { text: text }, voice: voice, audioConfig: audioConfig }));
}

// Reports once, however many pieces fail, and drops the replies still under way.
function failRequest(code) {
  currentRequest++;
  sendTtsError(code);
}

// --- Ask-AI call --------------------------------------------------------------

function sendAnswer(text) {
  var msg = {};
  msg[keys.ANSWER] = text;
  send(msg);  // lets the watch show the answer in the bubble while it speaks
}

function askAI(question, request) {
  var apiKey = localStorage.getItem('GEMINI_API_KEY') || '';
  if (!apiKey) {
    console.log('polly: no Gemini API key configured');
    sendTtsError(ERR_NO_AI_KEY);
    return;
  }

  var isNew = localStorage.getItem('GEMINI_NEW_FOR') === apiKey;
  var config = { maxOutputTokens: isNew ? AI_MAX_TOKENS_NEW : AI_MAX_TOKENS, temperature: 0.7 };
  if (!isNew) { config.thinkingConfig = { thinkingBudget: 0 }; }  // no thinking -> budget goes to the answer
  var body = JSON.stringify({
    system_instruction: { parts: [{ text: AI_SYSTEM }] },
    contents: [{ role: 'user', parts: [{ text: question }] }],
    generationConfig: config
  });
  var started = Date.now();

  var xhr = new XMLHttpRequest();
  // Key goes in the query string, same as the Google TTS call.
  xhr.open('POST', GEMINI_BASE + 'v1beta/models/' + (isNew ? GEMINI_MODEL_NEW : GEMINI_MODEL) +
    ':generateContent?key=' + encodeURIComponent(apiKey));
  xhr.setRequestHeader('Content-Type', 'application/json');
  xhr.timeout = 25000;
  xhr.onload = function () {
    if (request !== currentRequest) { return; }
    if (xhr.status === 404 && !isNew) {
      localStorage.setItem('GEMINI_NEW_FOR', apiKey);
      askAI(question, request);
      return;
    }
    if (xhr.status < 200 || xhr.status >= 300) {
      console.log('polly: AI HTTP ' + xhr.status + ': ' + xhr.responseText);
      sendTtsError(errorForStatus(xhr.status));
      return;
    }
    var answer = null;
    try {
      var data = JSON.parse(xhr.responseText);
      var cand = data.candidates && data.candidates[0];
      var parts = cand && cand.content && cand.content.parts;
      if (parts) {
        answer = '';
        for (var i = 0; i < parts.length; i++) {
          if (parts[i].text) { answer += parts[i].text; }
        }
      }
    } catch (e) {
      console.log('polly: AI response parse error: ' + e);
    }
    if (!answer || !answer.length) {
      sendTtsError(ERR_BAD_RESPONSE);
      return;
    }
    answer = answer.trim();
    console.log('polly: answer after ' + (Date.now() - started) + ' ms');
    sendAnswer(answer);
    speak(answer, request);
  };
  xhr.onerror = function () { if (request !== currentRequest) { return; } console.log('polly: AI request failed'); sendTtsError(ERR_OFFLINE); };
  xhr.ontimeout = function () { if (request !== currentRequest) { return; } console.log('polly: AI request timed out'); sendTtsError(ERR_OFFLINE); };
  xhr.send(body);
}

// --- Send to Claude -------------------------------------------------------------

// Spoken, so in the language of the voice. Has to fit s_confirmation in polly.c.
var CLAUDE_SENT_TEXT = {
  nl: 'Verstuurd naar Claude.',
  en: 'Sent to Claude.',
  de: 'An Claude gesendet.',
  fr: 'Envoyé à Claude.',
  es: 'Enviado a Claude.'
};

function sendToClaude(text, request) {
  claude.send(text, function (code) {
    if (request !== currentRequest) { return; }
    var msg = {};
    msg[keys.CLAUDE_RESULT] = code;
    if (code === claude.OK) {
      msg[keys.ANSWER] = CLAUDE_SENT_TEXT[voiceLanguageCode().slice(0, 2).toLowerCase()] || CLAUDE_SENT_TEXT.en;
    }
    send(msg);
  });
}

// --- Lifecycle ----------------------------------------------------------------

Pebble.addEventListener('showConfiguration', function () {
  Pebble.openURL(clay.generateUrl());
});

// Watch -> phone: a QUESTION (UP button -> ask AI, then speak the answer), a
// TRANSCRIPT (SELECT dictation -> speak verbatim) or a PHRASE (the same, for a quick
// phrase: its sound is kept). Or a CLAUDE_MESSAGE (UP held -> Claude plugin).
Pebble.addEventListener('appmessage', function (e) {
  var d = (e && e.payload) || {};
  if (typeof d.CHUNK_REQUEST === 'number') {
    // Flow-control credit from the watch: raise the high-water index and push.
    if (streamState && d.CHUNK_REQUEST > streamState.grantedMax) {
      streamState.grantedMax = d.CHUNK_REQUEST;
      pumpStream();
    }
  } else if (typeof d.QUESTION === 'string' && d.QUESTION.length) {
    streamState = null;
    askAI(d.QUESTION, ++currentRequest);
  } else if (typeof d.TRANSCRIPT === 'string' && d.TRANSCRIPT.length) {
    speak(d.TRANSCRIPT, ++currentRequest, false);
  } else if (typeof d.PHRASE === 'string' && d.PHRASE.length) {
    speak(d.PHRASE, ++currentRequest, true);
  } else if (typeof d.CLAUDE_MESSAGE === 'string' && d.CLAUDE_MESSAGE.length) {
    streamState = null;
    sendToClaude(d.CLAUDE_MESSAGE, ++currentRequest);
  } else if (typeof d.WARM_UP === 'number') {
    warmUp(TTS_BASE);
    if (d.WARM_UP & WARM_UP_AI) { warmUp(GEMINI_BASE); }
  }
});

// Clay settings saved: TTS_API_KEY / VOICE_LANG / VOICE_NAME are phone-only --
// the phone makes the TTS call, so they're kept in localStorage and stripped
// out (never reaching the watch) before the rest is forwarded.
Pebble.addEventListener('webviewclosed', function (e) {
  if (!e || !e.response) { return; }
  var s = clay.getSettings(e.response);

  localStorage.setItem('TTS_API_KEY', (s[keys.TTS_API_KEY] || '').toString().trim());
  localStorage.setItem('VOICE_LANG', (s[keys.VOICE_LANG] || '').toString().trim());
  localStorage.setItem('VOICE_NAME', (s[keys.VOICE_NAME] || '').toString().trim());
  localStorage.setItem('GEMINI_API_KEY', (s[keys.GEMINI_API_KEY] || '').toString().trim());
  delete s[keys.TTS_API_KEY];
  delete s[keys.VOICE_LANG];
  delete s[keys.VOICE_NAME];
  delete s[keys.GEMINI_API_KEY];

  Pebble.sendAppMessage(s, function () {}, function () {
    console.log('polly: settings send failed');
  });
});
