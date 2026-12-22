// Google's reply (base64 WAV, 16-bit) -> IMA ADPCM for the watch. 16 kHz at 4 bits
// is 8 KB per second: the same Bluetooth load as plain 8 kHz 8-bit sound, with
// twice the bandwidth and without its hiss. The decoder is src/c/adpcm.c.

var BASE64_VALUES = (function () {
  var chars = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
  var values = new Uint8Array(256);
  for (var i = 0; i < 256; i++) { values[i] = 255; }
  for (var j = 0; j < chars.length; j++) { values[chars.charCodeAt(j)] = j; }
  return values;
})();

function base64Decode(b64) {
  var bytes = new Uint8Array(Math.ceil(b64.length * 3 / 4));
  var length = 0, buffer = 0, bits = 0;
  for (var i = 0; i < b64.length; i++) {
    var value = BASE64_VALUES[b64.charCodeAt(i) & 255];
    if (value === 255) { continue; } // '=' padding / whitespace
    buffer = ((buffer << 6) | value) & 0xffffff;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      bytes[length++] = (buffer >> bits) & 0xff;
    }
  }
  return bytes.subarray(0, length);
}

// Scan the WAV's chunks for "data" rather than assume the textbook 44-byte header:
// an "fmt " chunk with extra fields or a "LIST" chunk would shift it.
function stripWavHeader(bytes) {
  function chunkId(offset) {
    return String.fromCharCode(bytes[offset], bytes[offset + 1], bytes[offset + 2], bytes[offset + 3]);
  }
  if (bytes.length < 12 || chunkId(0) !== 'RIFF' || chunkId(8) !== 'WAVE') {
    return bytes; // not a WAV -- assume already-raw PCM
  }
  var pos = 12;
  while (pos + 8 <= bytes.length) {
    var id = chunkId(pos);
    var size = (bytes[pos + 4] | (bytes[pos + 5] << 8) | (bytes[pos + 6] << 16) | (bytes[pos + 7] << 24)) >>> 0;
    var dataStart = pos + 8;
    if (id === 'data') {
      return bytes.subarray(dataStart, Math.min(dataStart + size, bytes.length));
    }
    pos = dataStart + size + (size & 1); // chunks are word-aligned
  }
  return bytes.subarray(44); // fallback: textbook header size
}

var INDEX_STEP = [-1, -1, -1, -1, 2, 4, 6, 8];
var STEPS = [
  7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66,
  73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449,
  494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272,
  2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
  11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
];

// `state` ({ predictor: 0, index: 0 } to begin with) carries over from one piece of
// a phrase to the next. An odd last sample is dropped so pieces join on whole bytes.
function adpcmEncode(pcm16, state) {
  var out = new Uint8Array(pcm16.length >> 2);
  var predictor = state.predictor, index = state.index;
  for (var i = 0; i < out.length * 2; i++) {
    var sample = ((pcm16[i * 2] | (pcm16[i * 2 + 1] << 8)) << 16) >> 16;
    var step = STEPS[index];
    var delta = sample - predictor;
    var code = 0;
    if (delta < 0) { code = 8; delta = -delta; }
    var diff = step >> 3;
    if (delta >= step) { code |= 4; delta -= step; diff += step; }
    if (delta >= step >> 1) { code |= 2; delta -= step >> 1; diff += step >> 1; }
    if (delta >= step >> 2) { code |= 1; diff += step >> 2; }
    predictor += (code & 8) ? -diff : diff;
    if (predictor > 32767) { predictor = 32767; } else if (predictor < -32768) { predictor = -32768; }
    index += INDEX_STEP[code & 7];
    if (index < 0) { index = 0; } else if (index > 88) { index = 88; }
    out[i >> 1] |= (i & 1) ? code << 4 : code;
  }
  state.predictor = predictor;
  state.index = index;
  return out;
}

// Splits a text on sentence ends into pieces to synthesise at the same time. The
// first is kept short, because it decides how soon Polly starts to talk; the rest
// are longer, which sounds more natural. A full stop after an initial, a number or a
// common abbreviation ("J. Smith", "3. ", "St. Paul") does not end a sentence.
var FIRST_PIECE_CHARS = 25;
var NEXT_PIECE_CHARS = 120;
var NOT_AN_END = /^(.|\d+|st|dr|mr|mrs|ms|prof|vs|no|nr|ca|bv|mw|dhr|jr|sr)$/i;

function splitText(text) {
  var pieces = [];
  var start = 0;
  var ends = /([^\s.!?]*)[.!?]+["')\]]*\s+/g;
  var match;
  while ((match = ends.exec(text))) {
    var end = match.index + match[0].length;
    if (match[0].charAt(match[1].length) === '.' && NOT_AN_END.test(match[1])) { continue; }
    if (end - start >= (pieces.length ? NEXT_PIECE_CHARS : FIRST_PIECE_CHARS)) {
      pieces.push(text.slice(start, end).trim());
      start = end;
    }
  }
  var rest = text.slice(start).trim();
  if (rest) { pieces.push(rest); }
  return pieces;
}

module.exports = {
  base64Decode: base64Decode,
  stripWavHeader: stripWavHeader,
  adpcmEncode: adpcmEncode,
  splitText: splitText
};
