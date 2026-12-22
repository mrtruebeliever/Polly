// Hands a dictated message to Core Devices' Claude plugin (coredevices/pebble-apps,
// claude/) through the Pebble app's plugin system. The plugin decides which chat gets
// it: a new one, or the default picked in its own settings. It answers with a receipt,
// not with Claude's reply.
var PLUGIN_UUID = '0d33014e-5d56-42ea-9665-3ebf182b4cfb';

// Worded by claude_error_text() in src/c/polly.c.
var OK = 0;
var NOT_INSTALLED = 1;
var NOT_SET_UP = 2;
var NOT_ALLOWED = 3;
var UNSURE = 4;
var FAILED = 5;
var NO_PLUGINS = 6;
var BUSY = 7;

function isInstalled() {
  try {
    return (Pebble.enumeratePlugins() || []).some(function (plugin) {
      return plugin.uuid === PLUGIN_UUID;
    });
  } catch (e) {
    return true;  // can't tell; let invokeAction report what is wrong
  }
}

function codeFor(result) {
  switch (result && result.code) {
    case 'AUTH_REQUIRED':
    case 'INVALID_ARGS':      // no default chat picked
    case 'NOT_FOUND':         // the default chat is gone
      return NOT_SET_UP;
    case 'PERMISSION_DENIED': // also while the phone is still asking the user
      return NOT_ALLOWED;
    case 'RATE_LIMITED':
      return BUSY;
    case 'TIMEOUT':
      return UNSURE;
    case 'PLUGIN_UNAVAILABLE':
      // Also how the plugin says that it does not know whether the message arrived.
      if (/uncertain/i.test(result.message || '')) { return UNSURE; }
      return isInstalled() ? FAILED : NOT_INSTALLED;
    default:
      return FAILED;
  }
}

// Calls `done` with one of the codes above. Never tries twice: a message that seemed to
// fail may have arrived.
function sendToClaude(text, done) {
  if (typeof Pebble.invokeAction !== 'function') {
    done(NO_PLUGINS);
    return;
  }
  if (!isInstalled()) {
    done(NOT_INSTALLED);
    return;
  }
  var request;
  try {
    request = Pebble.invokeAction({ plugin: PLUGIN_UUID, action: 'send_to_agent', args: { message: text } });
  } catch (e) {
    console.log('polly: invokeAction threw: ' + e);
    done(FAILED);
    return;
  }
  Promise.resolve(request).then(function (result) {
    if (result && result.ok) {
      done(OK);
    } else {
      console.log('polly: Claude failed: ' + (result && result.code) + ' ' + (result && result.message));
      done(codeFor(result));
    }
  }, function (e) {
    console.log('polly: Claude request rejected: ' + e);
    done(UNSURE);
  });
}

module.exports = { OK: OK, send: sendToClaude };
