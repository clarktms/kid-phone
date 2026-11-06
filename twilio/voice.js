// kid_phone: voice URL for the SIP domain and for the Twilio phone number(s).
//
// Three calls land here:
//   1. The phone INVITEs sip:+E164@<sip-domain>  -> dial that PSTN number if
//      it is on this phone's allowlist (toll-fraud block). No answerOnBridge:
//      early media then a 200 OK dropped the audio behind a home NAT.
//   2. The phone INVITEs sip:kidphone-XXXXXX@<sip-domain> -> dial that other
//      registered kid phone. Same, no answerOnBridge, no PSTN leg.
//   3. Someone calls the Twilio number -> if their number is on a phone's
//      allowlist, ring those phones (answerOnBridge, so the PSTN leg is not
//      answered, and not billed, until a child picks up). Anyone else is
//      rejected without answering.
//
// Allowlists: A_<6 hex> is that phone's own list (the SIP user is
// kidphone-<6 hex>). If that variable is absent, an inbound call does not
// ring that phone. ALLOWED is the union, used only when the calling phone
// has not published A_ yet (outbound). PHONES is every kidphone-* credential,
// at most 10. SIP_DOMAIN is the SIP domain host. CALLER_ID is the Twilio
// number. STIR_ALLOW_C is "0" to refuse attestation C and missing
// attestation; anything else (including unset) allows them. Failed
// attestation is always refused.
//
// The SIP user, STIR and "missing list" rules match src/call_allow.c, which
// the host test checks. A SIP URI is the angle-bracket URI, or the whole
// value when that value itself starts with sip:. A display name is not searched.
//
// The <Dial> posts back here when it ends (DialCallStatus set). If nobody
// picked up, the calling phone's leg is still open, so the child hears
// /no-answer.wav before Twilio hangs up.
//
// Language: X-Kidphone-Lang on the INVITE ("en", "ca", "es"), carried on as
// ?lang= because the Dial action does not repeat SIP headers.
const LANG_HEADER = 'X-Kidphone-Lang';
const FROM_HEADER = 'X-Kidphone-From';
const LANGS = {
  en: {
    asset: '/no-answer.wav',
    say: 'en-US',
    noAnswer: "They didn't answer the phone.",
    cantCall: "Sorry, this phone can't call that number.",
  },
  ca: {
    asset: '/no-answer-ca.wav',
    say: 'ca-ES',
    noAnswer: 'No han agafat el telèfon.',
    cantCall: 'Ho sento, aquest telèfon no pot trucar a aquest número.',
  },
  es: {
    asset: '/no-answer-es.wav',
    say: 'es-ES',
    noAnswer: 'No han contestado al teléfono.',
    cantCall: 'Lo siento, este teléfono no puede llamar a ese número.',
  },
};
// Silence after the clip, so the phone sees the call last longer than
// APP_SHORT_CALL_MS (5 s) even when the callee declines at once.
const NO_ANSWER_PAUSE_S = 4;

function langOf(event) {
  let code = event.lang;
  if (!code) {
    const want = ('SipHeader_' + LANG_HEADER).toLowerCase();
    const key = Object.keys(event).find((k) => k.toLowerCase() === want);
    code = key ? event[key] : '';
  }
  code = String(code || '').trim().toLowerCase();
  return Object.prototype.hasOwnProperty.call(LANGS, code) ? code : 'en';
}

function listOf(s) {
  return String(s || '').split(',').map((x) => x.trim()).filter(Boolean);
}

function hexOf(user) {
  const m = /^kidphone-([0-9a-f]{6})$/i.exec(String(user || ''));
  return m ? m[1].toLowerCase() : '';
}

// This phone's own list, or null when A_<hex> was never published.
// An empty list is published and matches nobody. Inbound uses null as
// "do not ring". Outbound may fall back to ALLOWED.
function ownList(context, user) {
  const hex = hexOf(user);
  if (!hex) return null;
  const key = 'A_' + hex;
  if (Object.prototype.hasOwnProperty.call(context, key)) return listOf(context[key]);
  return null;
}

function eventField(event, name) {
  if (event[name] != null && event[name] !== '') return String(event[name]);
  const want = name.toLowerCase();
  const key = Object.keys(event).find((k) => k.toLowerCase() === want);
  return key ? String(event[key] || '') : '';
}

// User of the angle-bracket SIP URI, or of a value that is itself a sip: URI.
function angleUser(value) {
  const s = String(value || '').trim();
  const lt = s.indexOf('<');
  let uri = '';
  if (lt >= 0) {
    const u = s.slice(lt + 1).trim();
    const low = u.toLowerCase();
    if (low.startsWith('sips:')) uri = u.slice(5);
    else if (low.startsWith('sip:')) uri = u.slice(4);
    else return '';
  } else {
    const low = s.toLowerCase();
    if (low.startsWith('sips:')) uri = s.slice(5);
    else if (low.startsWith('sip:')) uri = s.slice(4);
    else return '';
  }
  let user = uri.split(/[@;>\s]/, 1)[0];
  if (user.slice(0, 3).toLowerCase() === '%2b') user = '+' + user.slice(3);
  return user;
}

function canon(s) {
  s = String(s || '').trim();
  if (!s) return '';
  const peer = /^kidphone-([0-9a-f]{6})$/i.exec(s);
  if (peer) return 'kidphone-' + peer[1].toLowerCase();
  const fromSip = angleUser(s);
  if (fromSip) return canon(fromSip);
  let t = s.replace(/[^\d+]/g, '');
  if (t.startsWith('00')) t = '+' + t.slice(2);
  if (/^\+\d{8,15}$/.test(t) && t[1] !== '0') return t;
  return '';
}

function listHas(list, id) {
  const c = canon(id);
  return !!c && list.some((x) => canon(x) === c);
}

function sipUserOf(uri) {
  const m = /^kidphone-([0-9a-f]{6})$/i.exec(angleUser(uri));
  return m ? 'kidphone-' + m[1].toLowerCase() : '';
}

// Failed attestation never rings. C and "no attestation" are the setup
// choice (landlines often have neither A nor B). Anything else is refused.
function stirOk(verstat, allowC) {
  const v = String(verstat || '');
  if (!v) return !!allowC;
  if (v.indexOf('TN-Validation-Failed') === 0) return false;
  if (v === 'TN-Validation-Passed-A' || v === 'TN-Validation-Passed-B') return true;
  if (v === 'TN-Validation-Passed-C' || v === 'No-TN-Validation') return !!allowC;
  return false;
}

function stirAllowC(context) {
  if (context.STIR_ALLOW_C == null || context.STIR_ALLOW_C === '') return true;
  return String(context.STIR_ALLOW_C) !== '0';
}

// X-Kidphone-From on the INVITE Twilio sends the callee, so the flashing
// button is the caller and not the shared Twilio number.
function peerUri(user, domain, fromId) {
  let uri = 'sip:' + user + '@' + domain;
  if (fromId) uri += '?' + FROM_HEADER + '=' + encodeURIComponent(fromId);
  return uri;
}

exports.handler = function (context, event, callback) {
  const twiml = new Twilio.twiml.VoiceResponse();
  if (context.TEST_MODE === 'echo') {
    if (event.RecordingUrl) {
      twiml.say('Here is what I heard.');
      twiml.play(event.RecordingUrl);
      twiml.say('End of test. Goodbye.');
      twiml.hangup();
    } else {
      twiml.say('Echo test. This is Twilio talking to the handset. Speak after the beep.');
      twiml.record({ maxLength: 8, playBeep: true, timeout: 0, trim: 'do-not-trim' });
    }
    return callback(null, twiml);
  }
  const lang = langOf(event);
  const L = LANGS[lang];
  const base = context.DOMAIN_NAME ? 'https://' + context.DOMAIN_NAME : '';
  if (event.DialCallStatus) {
    const st = event.DialCallStatus;
    console.log('kid_phone dial ended', st, event.DialCallDuration || '', lang);
    if (st === 'no-answer' || st === 'busy' || st === 'canceled') {
      if (base) {
        twiml.play(base + L.asset);
      } else {
        twiml.say({ language: L.say }, L.noAnswer);
      }
      twiml.pause({ length: NO_ANSWER_PAUSE_S });
    }
    twiml.hangup();
    return callback(null, twiml);
  }

  const to = String(event.To || '');
  const domain = context.SIP_DOMAIN || '';
  // A call that arrived on the SIP domain. PSTN calls to the Twilio number
  // have an E.164 To, not a sip: URI.
  if (to.toLowerCase().startsWith('sip:')) {
    // SipUsername is the digest username Twilio passes when the credential
    // list authenticated the INVITE. The From user has to be that same
    // name. A missing username, or a display name that merely contains one,
    // does not authorize the call.
    const authUser = canon(eventField(event, 'SipUsername'));
    const fromUser = canon(angleUser(event.From) || event.From);
    const own = hexOf(authUser) ? ownList(context, authUser) : null;
    const allowed = own === null ? listOf(context.ALLOWED) : own;
    const action = base + '/voice' + (lang === 'en' ? '' : '?lang=' + lang);
    if (!hexOf(authUser) || !fromUser || fromUser !== authUser) {
      console.log('kid_phone reject sip identity', eventField(event, 'SipUsername'), fromUser);
      twiml.say({ language: L.say }, L.cantCall);
      twiml.hangup();
      return callback(null, twiml);
    }
    const peer = sipUserOf(to);
    if (peer) {
      console.log('kid_phone peer', authUser, '->', peer, lang);
      if (!domain || peer === authUser || !listHas(allowed, peer)) {
        twiml.say({ language: L.say }, L.cantCall);
        twiml.hangup();
        return callback(null, twiml);
      }
      // No answerOnBridge: this is the calling phone's leg (see the header).
      // X-Kidphone-From is the digest username, never a header the INVITE carried.
      const dial = twiml.dial({ callerId: context.CALLER_ID, timeout: 30, action: action, method: 'POST' });
      dial.sip(peerUri(peer, domain, authUser));
      return callback(null, twiml);
    }
    const dest = canon(angleUser(to));
    console.log('kid_phone call', authUser, '->', dest, lang);
    if (!dest || !listHas(allowed, dest)) {
      twiml.say({ language: L.say }, L.cantCall);
      twiml.hangup();
      return callback(null, twiml);
    }
    const dial = twiml.dial({ callerId: context.CALLER_ID, timeout: 30, action: action, method: 'POST' });
    dial.number(dest);
    return callback(null, twiml);
  }

  // PSTN -> the Twilio number. Reject unknown callers before answer.
  // A phone with no A_<hex> of its own is not rung (the shared union is
  // not a fallback here). X-Kidphone-From is the STIR-checked number.
  const fromNum = canon(event.From);
  if (!fromNum || !stirOk(event.StirVerstat, stirAllowC(context))) {
    console.log('kid_phone inbound stir reject', event.StirVerstat || '(none)', fromNum);
    twiml.reject({ reason: 'rejected' });
    return callback(null, twiml);
  }
  const phones = listOf(context.PHONES).filter((p) => hexOf(p)).slice(0, 10);
  const ring = phones.filter((p) => {
    const list = ownList(context, p);
    return list !== null && listHas(list, fromNum);
  });
  console.log('kid_phone inbound', fromNum, 'rings', ring.join(',') || '(none)');
  if (!domain || !ring.length) {
    twiml.reject({ reason: 'rejected' });
    return callback(null, twiml);
  }
  // answerOnBridge: the caller hears ringing from their carrier, and the
  // call is not answered (not billed) until a phone sends 200 OK. The phone
  // is the callee here, so this is not the early-media NAT failure above.
  const dial = twiml.dial({ timeout: 30, answerOnBridge: true });
  ring.slice(0, 10).forEach((p) => dial.sip(peerUri(p, domain, fromNum)));
  return callback(null, twiml);
};
