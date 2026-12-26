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
// has not published A_ yet (outbound). M_<6 hex> is that phone's mode.
// Absent, empty, or "k" is kid mode: outbound must be on A_ (or ALLOWED
// when A_ was never published) and inbound rings only when A_ contains the
// caller. A number typed on the phone is the same outbound INVITE, so it
// still has to be on that list. Kid mode publishes Calls allowed extras
// when either approved-list checkbox is on; the phone itself still refuses
// an extra outbound unless Allow outbound calls on approved list is on.
// "gaa", "gal", "gla" and "gll" are grownup mode. The second letter
// is outgoing (a = any number, l = the list) and the third is incoming.
// Full phone is gaa. A grownup phone is always offered an inbound call,
// including one that is not on its list, so the phone can decline it without
// ringing and remember the number. Kid phones are unchanged. Outbound 911
// is allowed for an authenticated phone; the phone itself only dials 911
// when that opt-in is on. PHONES is every kidphone-* credential,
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

// "k" unless M_<hex> is one of the grownup codes. Matches call_policy_code.
function phoneMode(context, user) {
  const hex = hexOf(user);
  if (!hex) return 'k';
  const key = 'M_' + hex;
  if (!Object.prototype.hasOwnProperty.call(context, key)) return 'k';
  const v = String(context[key] || '').trim().toLowerCase();
  if (v === 'gaa' || v === 'gal' || v === 'gla' || v === 'gll') return v;
  return 'k';
}

function outAny(mode) {
  return mode.length === 3 && mode.charAt(1) === 'a';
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
  if (t === '911' || t === '1911' || t === '+1911') return '911';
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
// button is the caller and not the shared Twilio number. On a call this
// phone places, that value is the authenticated SIP user (SipUsername when
// Twilio sends it, otherwise the From user).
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
    // The SIP domain has a credential list and no IP ACL, so Twilio
    // digest-authenticates the INVITE before this Function runs. Twilio does
    // not pass that username as SipUsername (confirmed on a real INVITE:
    // From is sip:kidphone-<hex>@<domain>, and SipUsername is absent).
    // When the parameter is present it still has to be kidphone-<hex> and
    // the same name as the From user. When it is absent, the From user is
    // that authenticated identity. A display name is not searched.
    const rawParam = eventField(event, 'SipUsername');
    const fromUser = canon(angleUser(event.From) || event.From);
    let authUser = '';
    let source = '';
    if (rawParam) {
      const sipUser = canon(rawParam);
      if (!hexOf(sipUser)) {
        console.log('kid_phone reject sip identity: SipUsername is not kidphone-<6 hex>', rawParam);
        twiml.say({ language: L.say }, L.cantCall);
        twiml.hangup();
        return callback(null, twiml);
      }
      if (!fromUser || fromUser !== sipUser) {
        console.log('kid_phone reject sip identity: From does not match SipUsername', sipUser, fromUser || '(none)');
        twiml.say({ language: L.say }, L.cantCall);
        twiml.hangup();
        return callback(null, twiml);
      }
      authUser = sipUser;
      source = 'SipUsername';
    } else if (!hexOf(fromUser)) {
      console.log('kid_phone reject sip identity: no SipUsername and From is not kidphone-<6 hex>', event.From || '(none)');
      twiml.say({ language: L.say }, L.cantCall);
      twiml.hangup();
      return callback(null, twiml);
    } else {
      authUser = fromUser;
      source = 'From (SipUsername absent)';
    }
    console.log('kid_phone sip identity', authUser, source);
    const own = ownList(context, authUser);
    const allowed = own === null ? listOf(context.ALLOWED) : own;
    const mode = phoneMode(context, authUser);
    const skipList = outAny(mode);
    const action = base + '/voice' + (lang === 'en' ? '' : '?lang=' + lang);
    const peer = sipUserOf(to);
    if (peer) {
      console.log('kid_phone peer', authUser, '->', peer, lang);
      if (!domain) {
        console.log('kid_phone reject peer: SIP domain is not set', authUser, peer);
        twiml.say({ language: L.say }, L.cantCall);
        twiml.hangup();
        return callback(null, twiml);
      }
      if (peer === authUser) {
        console.log('kid_phone reject peer: phone cannot call itself', authUser);
        twiml.say({ language: L.say }, L.cantCall);
        twiml.hangup();
        return callback(null, twiml);
      }
      if (!skipList && !listHas(allowed, peer)) {
        console.log('kid_phone reject peer: not on this phone allowlist', authUser, peer);
        twiml.say({ language: L.say }, L.cantCall);
        twiml.hangup();
        return callback(null, twiml);
      }
      // No answerOnBridge: this is the calling phone's leg (see the header).
      // X-Kidphone-From is the authenticated SIP user, never a header the INVITE carried.
      const dial = twiml.dial({ callerId: context.CALLER_ID, timeout: 30, action: action, method: 'POST' });
      dial.sip(peerUri(peer, domain, authUser));
      return callback(null, twiml);
    }
    const dest = canon(angleUser(to));
    console.log('kid_phone call', authUser, '->', dest, lang);
    if (!dest || (dest !== '911' && !skipList && !listHas(allowed, dest))) {
      console.log('kid_phone reject pstn: number is not on this phone allowlist', authUser, dest || '(none)');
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
  if (!fromNum) {
    console.log('kid_phone reject inbound: caller number is missing or not E.164', event.From || '(none)');
    twiml.reject({ reason: 'rejected' });
    return callback(null, twiml);
  }
  if (!stirOk(event.StirVerstat, stirAllowC(context))) {
    console.log('kid_phone reject inbound: STIR attestation refused', event.StirVerstat || '(none)', fromNum);
    twiml.reject({ reason: 'rejected' });
    return callback(null, twiml);
  }
  const phones = listOf(context.PHONES).filter((p) => hexOf(p)).slice(0, 10);
  const ring = phones.filter((p) => {
    const mode = phoneMode(context, p);
    if (mode !== 'k') return true;
    const list = ownList(context, p);
    return list !== null && listHas(list, fromNum);
  });
  console.log('kid_phone inbound', fromNum, 'rings', ring.join(',') || '(none)');
  if (!domain) {
    console.log('kid_phone reject inbound: SIP domain is not set', fromNum);
    twiml.reject({ reason: 'rejected' });
    return callback(null, twiml);
  }
  if (!ring.length) {
    console.log('kid_phone reject inbound: no phone allowlist contains this caller', fromNum);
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
