'use strict';

const $ = (id) => document.getElementById(id);
const modeNames = { practice: 'Practice', classic: 'Classic', challenge: 'Challenge' };
const blocks = [
  { key: 'sand', label: 'Sand' },
  { key: 'rock', label: 'Rock' },
  { key: 'brick', label: 'Brick' },
];
const prizeLabels = ['Class A', 'Class B', 'Class C'];
const keys = {
  arrowup: 'forward', w: 'forward', arrowdown: 'reverse', s: 'reverse',
  arrowleft: 'left', a: 'left', arrowright: 'right', d: 'right',
};
const directionLabels = { forward: 'Forward', reverse: 'Reverse', left: 'Turning left', right: 'Turning right' };
const modeButtons = [...document.querySelectorAll('.mode-tile')];
const defaultScoredSeconds = 60;
let roundTimes = { practice: 20, classic: defaultScoredSeconds, challenge: defaultScoredSeconds };

function durationLabel(seconds) {
  return seconds % 60 === 0
    ? `${seconds / 60} ${seconds === 60 ? 'minute' : 'minutes'}`
    : `${seconds} ${seconds === 1 ? 'second' : 'seconds'}`;
}

function boothTimeNote(mode) {
  const seconds = roundTimes[mode];
  return seconds === defaultScoredSeconds ? '' : ` Booth time limit is ${durationLabel(seconds)}.`;
}

function renderPlanDuration(mode) {
  const duration = durationLabel(roundTimes[mode]);
  $('plan-duration').textContent = mode === 'practice'
    ? `Tap Start for practice. Time limit: ${duration}.`
    : `Tap Start for the countdown. Driving begins at GO. Time limit: ${duration}.`;
}
const driveButtons = [...document.querySelectorAll('[data-direction]')];
const screenIds = ['lobby', 'planning', 'driving', 'practice-done', 'result'];
const privacyNoticeVersion = 1;

let connection = 'checking';
let currentScreen = 'lobby';
let game = null;
let round = null;
let hold = null;
let starting = false;
let checking = false;
let rules;
let audio;
let player = JSON.parse(sessionStorage.getItem('buildrush-player') || 'null');
if (player && Object.hasOwn(player, 'studentNumber')) {
  player = { ticket: player.ticket };
  sessionStorage.setItem('buildrush-player', JSON.stringify(player));
}
let consentAt = 0;
let consentDeclined = false;
let needsConsentRenewal = false;
const photoFragment = /^#finish-photo=([a-f0-9]{32})$/.exec(location.hash);
let photoResume = photoFragment?.[1] || sessionStorage.getItem('buildrush-finish-photo') || '';
let resumeExpired = false;
if (photoFragment) {
  sessionStorage.setItem('buildrush-finish-photo', photoResume);
  history.replaceState(history.state, '', location.pathname + location.search);
}
let queueState = '';
let queueChecking = false;
let preparingCountdown = false;
let countdownCancelled = false;

function show(screen) {
  currentScreen = screen;
  for (const id of screenIds) $(id).hidden = id !== screen;
  window.scrollTo(0, 0);
  if (screen === 'lobby') return;
  $(screen === 'planning' ? 'planning-title' : `${screen}-title`).focus({ preventScroll: true });
}

function notice(id, message = '') {
  $(id).textContent = message;
  $(id).hidden = !message;
}

function setConnection(state) {
  connection = state;
  $('connection').dataset.state = state;
  $('connectionLabel').textContent = {
    checking: 'Checking connection', live: 'Truck connected', demo: 'Simulation', offline: 'Truck disconnected',
  }[state];
  const ready = state === 'live' || state === 'demo';
  for (const button of modeButtons) button.disabled = !ready || starting || queueState !== 'approved';
  $('register-button').disabled = !ready || queueChecking || !consentAt;
  $('retry-link').hidden = state !== 'offline';
}

async function api(fields, keepalive = false, path = '/api/car', timeoutMs = 950) {
  const controller = new AbortController();
  const timeout = setTimeout(() => controller.abort(), timeoutMs);
  try {
    const options = { cache: 'no-store', signal: controller.signal };
    if (fields) Object.assign(options, {
      method: 'POST', body: new URLSearchParams(fields), keepalive,
      headers: { 'X-BuildRush': 'controller' },
    });
    const response = await fetch(path, options);
    const data = await response.json();
    if (!response.ok) {
      const error = new Error(data.error || 'The truck rejected the command.');
      error.status = response.status;
      throw error;
    }
    return data;
  } finally {
    clearTimeout(timeout);
  }
}

async function checkConnection() {
  if (checking || round || starting) return;
  checking = true;
  try {
    const status = await api(undefined, false, '/api/car', 3500);
    if (!status.ready || !status.rules) {
      setConnection('offline');
      notice('lobby-message', status.error || 'The controller is unavailable.');
      return;
    }
    rules = status.rules;
    roundTimes = status.roundTimes ?? roundTimes;
    for (const button of modeButtons) button.querySelector('.mode-tag').textContent = durationLabel(roundTimes[button.value]).toUpperCase();
    if (currentScreen === 'planning' && game) renderPlanDuration(game.mode);
    const values = blocks.map(({label}, i) => label + ' ' + rules.points[i] + ' pts each (' + rules.stock[i] + ' available)');
    const prizes = rules.thresholds.map((minimum, i) => prizeLabels[i] + ' ' + minimum + '+');
    $('classic-rules').textContent = 'Classic. The default time limit is 1 minute.' + boothTimeNote('classic') + ' ' + values.join('; ') + '. Max score ' + rules.scoreCap.toLocaleString() + '. Prize minimums: ' + prizes.join(', ') + '.';
    $('challenge-rules').textContent = 'Challenge. The default time limit is 1 minute.' + boothTimeNote('challenge') + ' Deliver the exact combination to earn the Challenge prize. The assigned target appears before you start.';
    $('challenge-examples').textContent = 'Possible targets (Sand / Rock / Brick): ' + rules.targets.map(target => target.join(' / ')).join('; ');
    setConnection(status.simulator ? 'demo' : 'live');
    notice('lobby-message');
  } catch {
    setConnection('offline');
    notice('lobby-message', 'Join the BuildRush-Car Wi-Fi and reopen this page, or retry the connection.');
  } finally {
    checking = false;
  }
}

function unlockSound() {
  const Audio = window.AudioContext || window.webkitAudioContext;
  if (!Audio) return;
  audio ??= new Audio();
  if (audio.state === 'suspended') audio.resume().catch(() => {});
}

function sound(frequency) {
  if (audio?.state !== 'running') return;
  const oscillator = audio.createOscillator();
  const gain = audio.createGain();
  const now = audio.currentTime;
  oscillator.frequency.value = frequency;
  gain.gain.setValueAtTime(.075, now);
  gain.gain.exponentialRampToValueAtTime(.001, now + .16);
  oscillator.connect(gain).connect(audio.destination);
  oscillator.start(now);
  oscillator.stop(now + .16);
}

function displayBlocks(container, counts, description, showPoints = false) {
  container.replaceChildren(...blocks.map((block, index) => {
    const card = document.createElement('div');
    card.className = 'block-card';
    const swatch = document.createElement('span');
    swatch.className = `swatch ${block.key}`;
    swatch.setAttribute('aria-hidden', 'true');
    const title = document.createElement('strong');
    title.textContent = block.label;
    const detail = document.createElement('span');
    detail.textContent = `${counts[index]} ${description}`;
    card.append(swatch, title, detail);
    if (showPoints) {
      const points = document.createElement('span');
      points.textContent = `${rules.points[index]} pts each`;
      card.append(points);
    }
    return card;
  }));
}

async function showStartCountdown() {
  const display = $('start-countdown');
  preparingCountdown = true;
  countdownCancelled = false;
  $('start-actions').hidden = true;
  display.hidden = false;
  display.scrollIntoView({ block: 'center' });
  for (const label of ['3', '2', '1', 'GO']) {
    if (countdownCancelled || document.hidden) return false;
    display.textContent = label;
    await new Promise(resolve => setTimeout(resolve, label === 'GO' ? 350 : 1000));
  }
  return !countdownCancelled && !document.hidden;
}

async function startRound() {
  if (!game || queueState !== 'approved' || starting || round) return;
  starting = true;
  setConnection(connection);
  $('start-challenge').disabled = true;
  notice('lobby-message');
  notice('plan-message');
  try {
    if (game.mode !== 'practice' && !(await showStartCountdown())) {
      notice('plan-message', 'Countdown paused when you left the page. Tap Start to try again.');
      return;
    }
    const { token, durationMs, recordId } = await api({
      action: 'start', mode: game.mode, ticket: player.ticket, target: game.targetIndex,
    });
    game.recordId = recordId;
    round = { token, sequence: 0, pending: false, reconnectingSince: null, nextPulseAt: 0,
      durationMs, deadline: performance.now() + durationMs };
    $('driving-title').textContent = modeNames[game.mode].toUpperCase();
    $('timer-label').textContent = durationMs ? 'TIME LEFT' : 'PRACTICE';
    $('finish').hidden = game.mode === 'practice';
    $('finish').disabled = false;
    const target = $('drive-target');
    target.hidden = !game.target;
    if (game.target) displayBlocks(target, game.target, 'required');
    notice('drive-message');
    renderHold();
    renderTimer();
    show('driving');
    sound(480);
  } catch (error) {
    const message = error.name === 'AbortError' || error instanceof TypeError
      ? 'The truck did not answer. Check the Wi-Fi and try again.' : error.message;
    notice(currentScreen === 'planning' ? 'plan-message' : 'lobby-message', message);
  } finally {
    preparingCountdown = false;
    $('start-countdown').hidden = true;
    $('start-actions').hidden = false;
    starting = false;
    setConnection(connection);
    $('start-challenge').disabled = queueState !== 'approved';
  }
}

function renderTimer() {
  if (!round) return;
  const seconds = Math.max(0, Math.ceil((round.deadline - performance.now()) / 1000));
  const label = round.durationMs ? `${Math.floor(seconds / 60)}:${String(seconds % 60).padStart(2, '0')}` : 'FREE';
  if ($('timer').textContent !== label) $('timer').textContent = label;
  if (round.durationMs && seconds === 0 && hold) stopDrive();
}

function renderHold() {
  for (const button of driveButtons) button.dataset.held = String(button.dataset.direction === hold?.direction);
  const moving = hold ? directionLabels[hold.direction] : 'Truck stopped';
  if ($('movement').textContent !== moving) $('movement').textContent = moving;
}

function beginHold(direction, input) {
  if (!round || round.reconnectingSince !== null || hold || (round.durationMs && performance.now() >= round.deadline)) return false;
  hold = { direction, input };
  renderHold();
  pulse(true);
  return true;
}

function stopDrive() {
  hold = null;
  renderHold();
  pulse(true);
}

async function pulse(immediate = false) {
  const active = round;
  if (!active || (!immediate && (active.pending || performance.now() < active.nextPulseAt))) return;
  active.nextPulseAt = performance.now() + (hold ? 100 : 1200);
  if (!immediate) active.pending = true;
  const sequence = ++active.sequence;
  try {
    const data = await api({ action: 'drive', token: active.token, sequence, direction: hold?.direction || 'stop' });
    if (round !== active) return;
    if (data.state === 'ended') {
      if (data.reason === 'link') interrupted('The drive connection expired. Return to the queue to try again.');
      else completeRound();
    } else if (sequence === active.sequence && active.reconnectingSince !== null) {
      active.reconnectingSince = null;
      notice('drive-message', 'Truck connected again. Press and hold a direction to drive.');
    }
  } catch (error) {
    if (round !== active || sequence !== active.sequence) return;
    if (error.status === 409) {
      interrupted('This drive is no longer active. Check your queue status to continue.');
    } else {
      if (active.reconnectingSince === null) {
        active.reconnectingSince = performance.now();
        active.nextPulseAt = 0;
      }
      hold = null;
      renderHold();
      notice('drive-message', 'Truck stopped. Reconnecting to BuildRush-Car. The round timer keeps running.');
    }
  } finally {
    if (!immediate) active.pending = false;
  }
}

function clearRound() {
  const active = round;
  round = null;
  hold = null;
  renderHold();
  return active;
}

function interrupted(message) {
  clearRound();
  setFinishPhotoAvailable(false);
  $('result-title').textContent = 'ROUND INTERRUPTED';
  $('result-detail').textContent = message;
  $('result-blocks').hidden = true;
  $('next-player').hidden = true;
  $('rejoin-queue').hidden = !player;
  notice('result-message');
  show('result');
  refreshQueue();
}

async function finishRound() {
  const active = clearRound();
  if (!active) return;
  $('finish').disabled = true;
  try {
    const data = await api({ action: 'finish', token: active.token }, true);
    if (data.reason === 'link') interrupted('The connection expired. Start a new round to drive again.');
    else completeRound();
  } catch {
    interrupted('The truck did not confirm the end of the round. Reconnect to play again.');
  }
}

function completeRound() {
  clearRound();
  sound(350);
  if (game.mode === 'practice') {
    game = null;
    document.querySelector('.mode-tile[value="practice"]').hidden = true;
    show('practice-done');
    refreshQueue();
    return;
  }
  showFinishPhoto(false);
  refreshQueue();
}

$('finish-practice').addEventListener('click', () => {
  show('lobby');
  $('modes').scrollIntoView();
  notice('queue-status', 'Practice complete. Choose Classic or Challenge.');
});

function openFinishPhotoGuide() {
  const dialog = $('photo-step');
  if (dialog.open) return;
  dialog.showModal();
  $('photo-title').focus();
}

function setFinishPhotoAvailable(available) {
  const reopen = $('show-photo-guide');
  const resumePhoto = available && reopen.hidden && photoResume;
  reopen.hidden = !available;
  const dialog = $('photo-step');
  if (!available && dialog.open) {
    stopCamera();
    dialog.close();
  }
  dialog.hidden = !available;
  if (resumePhoto) openFinishPhotoGuide();
}

function showFinishPhoto(submitted, vision = 'offline') {
  $('result-title').textContent = submitted
    ? (vision === 'scoring' ? 'SCORING PHOTO' : 'PHOTO RECEIVED')
    : 'TAKE YOUR FINISH PHOTO';
  $('result-detail').textContent = vision === 'retake' ? 'Retake the photo from above. Keep the entire finish zone and every block visible.'
    : submitted ? (vision === 'offline'
      ? 'Your photo was received. Ask the facilitator to connect the booth laptop to BuildRush-Car and start the AI scorer.'
      : 'Your result will appear here after the AI checks the finish photo.')
    : 'Ask the facilitator, then tap Evaluate to take your finish photo.';
  $('photo-instructions').textContent = vision === 'retake'
    ? 'Retake from directly above. Keep every block and the entire finish zone visible.'
    : 'Photograph the entire finish zone from above. Keep all blocks visible in one layer.';
  $('photo-browser').hidden = Boolean(photoResume);
  $('result-blocks').hidden = true;
  $('check-photo-status').hidden = !submitted;
  $('next-player').hidden = true;
  $('rejoin-queue').hidden = true;
  if (currentScreen !== 'result') show('result');
  setFinishPhotoAvailable(!submitted);
}

const booth = (fields, timeoutMs = 5000) => api(fields, false, '/api/booth', timeoutMs);

function boothError(error) {
  return error.status ? error.message : 'The truck did not answer. Stay on BuildRush-Car Wi-Fi and try again.';
}

function showResult(result) {
  setFinishPhotoAvailable(false);
  $('check-photo-status').hidden = true;
  $('rejoin-queue').hidden = true;
  $('result-title').textContent = result.prize ? result.prize.toUpperCase() + ' WON' : 'ROUND COMPLETE';
  const outcome = result.mode === 'practice' ? 'Practice round saved.'
    : result.score !== null ? result.score + ' points'
    : result.prize ? 'Exact match.' : 'The delivered blocks did not match the target.';
  const total = result.counts?.reduce((sum, count) => sum + count, 0);
  $('result-detail').textContent = total === undefined
    ? outcome
    : `${total} ${total === 1 ? 'block' : 'blocks'} counted · ${outcome}`;
  $('result-blocks').hidden = !result.counts;
  if (result.counts) displayBlocks($('result-blocks'), result.counts, 'delivered');
  $('next-player').hidden = false;
  $('next-player').textContent = photoResume ? 'Back to player page' : 'New registration';
  show('result');
}

async function refreshQueue() {
  if ((!player && !photoResume) || resumeExpired || round || starting || queueChecking) return;
  queueChecking = true;
  try {
    const status = await booth(photoResume ? { action: 'photo-status', photoPass: photoResume } : { action: 'player', ticket: player.ticket });
    const { state, result, practiceUsed, photoSubmitted, vision } = status;
    needsConsentRenewal = state === 'consent-required';
    renderRegistrationPrivacy();
    document.querySelector('.mode-tile[value="practice"]').hidden = Boolean(practiceUsed);
    if (state === 'tally') {
      notice('result-message');
      showFinishPhoto(photoSubmitted, vision);
    }
    if (['waiting', 'approved'].includes(state) && currentScreen === 'result' && !$('rejoin-queue').hidden) {
      $('rejoin-queue').hidden = true;
      show('lobby');
    }
    if (state === queueState) return;
    if (queueState === 'tally' && state !== 'tally') resetFinishPhoto();
    queueState = state;
    $('entry').hidden = state !== 'approved';
    setConnection(connection);
    const messages = {
      waiting: 'Waiting for your turn. The booth operator will call you when the truck is available.',
      approved: 'Your turn is approved. Choose a mode, then press Start.',
      playing: 'Your round is in progress.',
      tally: 'Take a finish photo to get your results.',
      interrupted: 'Round interrupted. Ask the booth operator to approve your turn again.',
      'consent-required': 'Read the privacy notice to continue your existing registration.',
    };
    notice('queue-status', messages[state]);
    $('start-challenge').disabled = state !== 'approved';
    if (state === 'complete') showResult(result);
    else if (state === 'interrupted' && currentScreen !== 'result') {
      interrupted('The drive connection expired. Return to the queue to try again.');
    } else if (['waiting', 'approved'].includes(state) && currentScreen === 'result') show('lobby');
    else if (state !== 'approved' && currentScreen === 'planning') show('lobby');
  } catch (error) {
    if (!$('check-photo-status').hidden) notice('result-message', boothError(error));
    if (photoResume) {
      if (error.status === 410) {
        resumeExpired = true;
        resetFinishPhoto();
        $('result-title').textContent = 'PHOTO LINK EXPIRED';
        $('result-detail').textContent = 'Return to the original game screen and ask the facilitator for help.';
        $('next-player').textContent = 'Back to player page';
        $('next-player').hidden = false;
      }
      notice('result-message', error.message);
      return;
    }
    if (error.status === 404) {
      player = null;
      queueState = '';
      consentAt = 0;
      needsConsentRenewal = false;
      sessionStorage.removeItem('buildrush-player');
      $('entry').hidden = true;
      renderRegistrationPrivacy();
    }
    notice('queue-status', boothError(error));
  } finally {
    queueChecking = false;
    setConnection(connection);
  }
}

const photoInput = $('finish-photo');
const savedPhotoInput = $('saved-photo');
const cameraPreview = $('camera-preview');
const liveCameraSupported = Boolean(window.isSecureContext && navigator.mediaDevices?.getUserMedia);
let cameraFacing = 'environment';
let cameraRequest = 0;
let cameraStream;
let photoPreviewUrl = '';
let preparedPhoto;
let pendingPhotoAccess;

function closePhotoAccess() {
  const request = pendingPhotoAccess;
  pendingPhotoAccess = undefined;
  $('photo-access').hidden = true;
  return request;
}

function requestPhotoAccess(button, useGallery, open) {
  pendingPhotoAccess = { button, open };
  $('photo-access-title').textContent = useGallery ? 'Choose one photo' : 'Use your camera?';
  $('photo-access-detail').textContent = useGallery
    ? 'BuildRush can read the finish-zone photo you select.'
    : 'BuildRush uses the camera to photograph the finish zone for scoring.';
  $('allow-photo-access').textContent = useGallery ? 'Allow photo selection' : 'Allow camera';
  $('photo-access').hidden = false;
  $('photo-access-title').focus();
}

function stopCamera() {
  cameraRequest++;
  cameraStream?.getTracks().forEach(track => track.stop());
  cameraStream = undefined;
  cameraPreview.srcObject = null;
  $('camera-view').hidden = true;
  $('camera-light').hidden = true;
  $('camera-light').setAttribute('aria-pressed', 'false');
  $('take-photo').disabled = true;
  $('take-photo').hidden = true;
  $('open-camera').hidden = Boolean(preparedPhoto);
  $('flip-camera').hidden = liveCameraSupported;
}

function clearPhotoSelection() {
  if (photoPreviewUrl) URL.revokeObjectURL(photoPreviewUrl);
  photoPreviewUrl = '';
  preparedPhoto = null;
  photoInput.value = '';
  savedPhotoInput.value = '';
  $('open-camera').hidden = false;
  $('photo-preview').removeAttribute('src');
  $('photo-preview').hidden = true;
  $('photo-review').hidden = true;
}

function resetFinishPhoto() {
  stopCamera();
  clearPhotoSelection();
  $('check-photo-status').hidden = true;
  $('photo-link').value = '';
  $('photo-link-panel').hidden = true;
  $('camera-help').hidden = true;
  notice('photo-message');
  setFinishPhotoAvailable(false);
}

async function compressFinishPhoto(fileUrl) {
  const image = new Image();
  image.src = fileUrl;
  await image.decode();
  const canvas = document.createElement('canvas');
  for (const size of [640, 520, 400, 320]) {
    const ratio = Math.min(1, size / Math.max(image.width, image.height));
    canvas.width = Math.max(1, Math.round(image.width * ratio));
    canvas.height = Math.max(1, Math.round(image.height * ratio));
    canvas.getContext('2d').drawImage(image, 0, 0, canvas.width, canvas.height);
    const jpeg = canvas.toDataURL('image/jpeg', .65);
    const encoded = jpeg.slice(jpeg.indexOf(',') + 1);
    if (encoded.length <= 24000 && encoded.startsWith('/9j/')) return encoded;
  }
  throw new Error('This photo is too large. Retake it with only the finish zone in frame.');
}

$('show-photo-guide').addEventListener('click', openFinishPhotoGuide);
$('close-photo-guide').addEventListener('click', () => $('photo-step').close());
$('photo-step').addEventListener('close', () => {
  stopCamera();
  closePhotoAccess();
});
$('allow-photo-access').addEventListener('click', () => {
  const request = closePhotoAccess();
  if (!request) return;
  request.button.focus();
  request.open();
});
$('cancel-photo-access').addEventListener('click', () => closePhotoAccess()?.button.focus());
$('check-photo-status').addEventListener('click', refreshQueue);

function flipFacing() {
  cameraFacing = cameraFacing === 'environment' ? 'user' : 'environment';
}

async function launchCamera({ exactFacing = false } = {}) {
  if (!liveCameraSupported) {
    photoInput.setAttribute('capture', cameraFacing);
    $('camera-help').hidden = false;
    photoInput.click();
    return;
  }
  stopCamera();
  const request = cameraRequest;
  notice('photo-message', 'Waiting for camera permission…');
  try {
    const stream = await navigator.mediaDevices.getUserMedia({
      video: { facingMode: exactFacing ? { exact: cameraFacing } : { ideal: cameraFacing } },
      audio: false,
    });
    if (request !== cameraRequest || !$('photo-step').open) {
      stream.getTracks().forEach(track => track.stop());
      return;
    }
    cameraStream = stream;
    const track = stream.getVideoTracks()[0];
    cameraFacing = track.getSettings().facingMode || cameraFacing;
    $('camera-light').hidden = !track.getCapabilities?.().torch;
    $('camera-view').hidden = false;
    $('open-camera').hidden = true;
    $('take-photo').hidden = false;
    $('flip-camera').hidden = false;
    cameraPreview.srcObject = stream;
    await cameraPreview.play();
    if (request !== cameraRequest) return;
    $('take-photo').disabled = false;
    notice('photo-message');
  } catch (error) {
    if (request !== cameraRequest) return;
    stopCamera();
    notice('photo-message', error.name === 'NotAllowedError'
      ? 'Camera permission was denied. You can choose a photo from the gallery.'
      : 'This camera could not open. Try the camera again or choose a photo from the gallery.');
  }
}

for (const id of ['open-camera', 'retake-photo']) {
  $(id).addEventListener('click', event => requestPhotoAccess(event.currentTarget, false, launchCamera));
}
$('flip-camera').hidden = liveCameraSupported;
$('flip-camera').addEventListener('click', event => {
  const flipAndOpen = () => {
    flipFacing();
    $('open-camera').setAttribute('aria-label', cameraFacing === 'user' ? 'Open front camera' : 'Open rear camera');
    launchCamera({ exactFacing: true });
  };
  if (cameraStream) flipAndOpen();
  else requestPhotoAccess(event.currentTarget, false, flipAndOpen);
});
$('camera-light').addEventListener('click', async () => {
  const button = $('camera-light');
  const track = cameraStream?.getVideoTracks()[0];
  if (!track) return;
  const on = button.getAttribute('aria-pressed') === 'true';
  button.disabled = true;
  try {
    await track.applyConstraints({ advanced: [{ torch: !on }] });
    if (cameraStream?.getVideoTracks()[0] === track) button.setAttribute('aria-pressed', String(!on));
  } catch {
    if (cameraStream?.getVideoTracks()[0] === track) notice('photo-message', 'Flashlight is unavailable on this camera.');
  } finally {
    button.disabled = false;
  }
});
$('take-photo').addEventListener('click', () => {
  if (!cameraPreview.videoWidth || !cameraPreview.videoHeight) return;
  const canvas = document.createElement('canvas');
  canvas.width = cameraPreview.videoWidth;
  canvas.height = cameraPreview.videoHeight;
  canvas.getContext('2d').drawImage(cameraPreview, 0, 0);
  stopCamera();
  const request = cameraRequest;
  canvas.toBlob(photo => {
    if (photo && request === cameraRequest && $('photo-step').open) previewSelectedPhoto(photo);
  }, 'image/jpeg', .9);
});
$('remove-photo').addEventListener('click', () => {
  clearPhotoSelection();
  notice('photo-message', 'Photo removed. Take or choose another photo when ready.');
  $('open-camera').focus();
});

$('choose-photo').addEventListener('click', event => {
  requestPhotoAccess(event.currentTarget, true, () => {
    stopCamera();
    savedPhotoInput.click();
  });
});

$('photo-browser').addEventListener('click', async () => {
  if (!player || photoResume) return;
  const button = $('photo-browser');
  button.disabled = true;
  try {
    const { photoPass } = await api({ action: 'photo-handoff', ticket: player.ticket }, false, '/api/booth', 3500);
    $('photo-link').value = `${location.origin}/#finish-photo=${photoPass}`;
    $('photo-link-panel').hidden = false;
    $('photo-link').focus();
    $('photo-link').select();
    notice('photo-message');
  } catch (error) {
    notice('photo-message', error.message);
  } finally {
    button.disabled = false;
  }
});

$('copy-photo-link').addEventListener('click', async () => {
  const link = $('photo-link');
  link.focus();
  link.select();
  try {
    if (navigator.clipboard?.writeText) await navigator.clipboard.writeText(link.value);
    else if (!document.execCommand('copy')) throw new Error();
    notice('photo-message', 'Link copied. Open Chrome and paste it in the address bar.');
  } catch {
    notice('photo-message', 'Press and hold the selected link to copy it, then paste it in your browser.');
  }
});

function previewPhoto(event) {
  const input = event.currentTarget;
  const photo = input.files[0];
  if (!photo || !$('photo-step').open) return;
  input.value = '';
  previewSelectedPhoto(photo);
}

async function previewSelectedPhoto(photo) {
  if (photoPreviewUrl) URL.revokeObjectURL(photoPreviewUrl);
  const url = URL.createObjectURL(photo);
  photoPreviewUrl = url;
  preparedPhoto = null;
  $('open-camera').hidden = false;
  $('photo-preview').hidden = true;
  $('photo-review').hidden = true;
  notice('photo-message', 'Preparing photo…');
  try {
    const encoded = await compressFinishPhoto(url);
    if (url !== photoPreviewUrl) return;
    preparedPhoto = encoded;
    $('photo-preview').src = url;
    $('photo-preview').hidden = false;
    $('photo-review').hidden = false;
    $('open-camera').hidden = true;
    notice('photo-message');
    if ($('photo-step').open) $('submit-photo').scrollIntoView({ block: 'nearest' });
  } catch (error) {
    if (url === photoPreviewUrl) notice('photo-message', error.message || 'Retake the photo and try again.');
  }
}

photoInput.addEventListener('change', previewPhoto);
savedPhotoInput.addEventListener('change', previewPhoto);

$('submit-photo').addEventListener('click', async () => {
  if (!preparedPhoto || (!player && !photoResume)) return;
  const controls = [$('submit-photo'), $('retake-photo'), $('remove-photo'), $('open-camera'), $('choose-photo'), photoInput, savedPhotoInput];
  for (const control of controls) control.disabled = true;
  stopCamera();
  notice('photo-message', 'Sending your finish photo…');
  try {
    const credential = photoResume ? { photoPass: photoResume } : { ticket: player.ticket };
    await api({ action: 'photo-submit', ...credential, image: preparedPhoto }, false, '/api/booth', 8000);
    if (queueState !== 'complete' && !resumeExpired) {
      resetFinishPhoto();
      showFinishPhoto(true, 'pending');
      notice('result-message');
    }
    refreshQueue();
  } catch (error) {
    notice('photo-message', boothError(error));
    refreshQueue();
  } finally {
    for (const control of controls) control.disabled = false;
  }
});

function renderRegistrationPrivacy() {
  const needsDecision = (!player && !consentAt) || needsConsentRenewal;
  $('privacy-notice').hidden = !needsDecision || consentDeclined;
  $('privacy-declined').hidden = !consentDeclined;
  $('registration').hidden = Boolean(player) || !consentAt || consentDeclined;
  $('register-link').hidden = Boolean(player);
  $('modes-title').textContent = player ? 'PLAYER LOBBY' : 'REGISTER TO PLAY';
}

function consentFields(timestamp) {
  return { consent: 'agreed', consentVersion: privacyNoticeVersion, consentAt: timestamp };
}

$('privacy-agree').addEventListener('click', async () => {
  if (queueChecking) return;
  const acceptedAt = Math.floor(Date.now() / 1000);
  if (needsConsentRenewal && player) {
    queueChecking = true;
    $('privacy-agree').disabled = $('privacy-disagree').disabled = true;
    try {
      await booth({ action: 'renew-consent', ticket: player.ticket, ...consentFields(acceptedAt) });
      needsConsentRenewal = false;
      notice('queue-status', 'Consent saved.');
    } catch (error) {
      notice('queue-status', error.message);
    } finally {
      queueChecking = false;
      $('privacy-agree').disabled = $('privacy-disagree').disabled = false;
    }
    renderRegistrationPrivacy();
    refreshQueue();
    return;
  }
  consentAt = acceptedAt;
  renderRegistrationPrivacy();
  setConnection(connection);
  $('student-name').focus();
});

$('privacy-disagree').addEventListener('click', () => {
  consentAt = 0;
  consentDeclined = true;
  needsConsentRenewal = false;
  player = null;
  queueState = '';
  sessionStorage.removeItem('buildrush-player');
  $('registration').reset();
  delete $('registration').dataset.ticket;
  $('entry').hidden = true;
  notice('queue-status');
  renderRegistrationPrivacy();
  $('privacy-declined-title').focus();
});

$('register-link').addEventListener('click', () => {
  consentDeclined = false;
  renderRegistrationPrivacy();
});

$('registration').addEventListener('submit', async (event) => {
  event.preventDefault();
  if (!consentAt || player || queueChecking || consentDeclined) return;
  const nameInput = $('student-name');
  const name = nameInput.value.trim();
  if (!/[A-Za-zÀ-ÖØ-öø-ÿ]/.test(name)) {
    nameInput.setCustomValidity('Enter a name containing at least one letter.');
    nameInput.reportValidity();
    return;
  }
  queueChecking = true;
  $('register-button').disabled = true;
  const ticket = $('registration').dataset.ticket || Array.from(crypto.getRandomValues(new Uint8Array(16)), value => value.toString(16).padStart(2, '0')).join('');
  $('registration').dataset.ticket = ticket;
  const studentNumber = $('student-number').value;
  try {
    const registeredAt = Math.max(consentAt, Math.floor(Date.now() / 1000));
    try {
      await booth({ action: 'register', ticket, name, studentNumber, registeredAt, ...consentFields(consentAt) }, 8000);
    } catch (error) {
      if (error.status) throw error;
      // The ESP32 may have saved the registration before the response timed out.
      await booth({ action: 'player', ticket }).catch(() => { throw error; });
    }
    player = { ticket };
    sessionStorage.setItem('buildrush-player', JSON.stringify(player));
    consentAt = 0;
    $('registration').reset();
    renderRegistrationPrivacy();
    notice('queue-status', 'Registration saved.');
  } catch (error) {
    notice('queue-status', boothError(error));
  } finally {
    queueChecking = false;
    setConnection(connection);
    refreshQueue();
  }
});

for (const [id, invalid] of [['student-name', /[^A-Za-zÀ-ÖØ-öø-ÿ '.-]/g], ['student-number', /[^0-9]/g]]) {
  const input = $(id);
  const clean = () => {
    input.setCustomValidity('');
    input.value = input.value.replaceAll('’', "'").replace(invalid, '');
  };
  input.addEventListener('input', event => { if (!event.isComposing) clean(); });
  input.addEventListener('compositionend', clean);
}

$('entry').addEventListener('submit', (event) => {
  event.preventDefault();
  const mode = event.submitter?.value;
  if (!Object.hasOwn(modeNames, mode) || queueState !== 'approved' || !player || starting) return;
  unlockSound();
  game = { mode, target: null, targetIndex: 0 };
  if (mode === 'challenge') {
    const index = Math.floor(Math.random() * rules.targets.length);
    game.target = rules.targets[index];
    game.targetIndex = index + 1;
    displayBlocks($('plan-target'), game.target, 'required');
  } else if (mode === 'classic') {
    displayBlocks($('plan-target'), rules.stock, 'available', true);
    const prizes = rules.thresholds.map((minimum, i) => `${prizeLabels[i]} ${minimum}+`);
    $('classic-scoring').textContent = `Max score ${rules.scoreCap.toLocaleString()}. Prize minimums ${prizes.join(', ')}.`;
  }
  $('plan-target').hidden = mode === 'practice';
  $('classic-scoring').hidden = mode !== 'classic';
  $('challenge-scoring').hidden = !game.target;
  $('plan-mode').hidden = mode !== 'challenge';
  $('planning-title').textContent = mode === 'challenge' ? 'PLAN YOUR ROUTE' : modeNames[mode].toUpperCase();
  renderPlanDuration(mode);
  notice('plan-message');
  show('planning');
  checkConnection();
});

$('rejoin-queue').addEventListener('click', async () => {
  const button = $('rejoin-queue');
  if (!player || button.disabled) return;
  button.disabled = true;
  try {
    await booth({ action: 'requeue-interrupted', ticket: player.ticket });
    game = null;
    queueState = '';
    show('lobby');
  } catch (error) {
    notice('result-message', boothError(error));
  } finally {
    button.disabled = false;
    refreshQueue();
  }
});

$('next-player').addEventListener('click', () => {
  resetFinishPhoto();
  if (photoResume) {
    photoResume = '';
    resumeExpired = false;
    queueState = '';
    sessionStorage.removeItem('buildrush-finish-photo');
    renderRegistrationPrivacy();
    show('lobby');
    refreshQueue();
    return;
  }
  sessionStorage.removeItem('buildrush-player');
  player = null;
  game = null;
  queueState = '';
  consentAt = 0;
  consentDeclined = false;
  needsConsentRenewal = false;
  $('registration').reset();
  delete $('registration').dataset.ticket;
  renderRegistrationPrivacy();
  document.querySelector('.mode-tile[value="practice"]').hidden = false;
  $('entry').hidden = true;
  notice('queue-status');
  show('lobby');
});
setInterval(refreshQueue, 2400);
renderRegistrationPrivacy();
if (photoResume) {
  $('result-title').textContent = 'OPENING FINISH PHOTO';
  show('result');
}
refreshQueue();

$('start-challenge').addEventListener('click', () => { unlockSound(); startRound(); });
$('finish').addEventListener('click', finishRound);
$('stop').addEventListener('click', stopDrive);
$('retry-link').addEventListener('click', checkConnection);
for (const button of document.querySelectorAll('[data-home]')) {
  button.addEventListener('click', () => {
    if (starting || game?.saving) return;
    game = null;
    show('lobby');
    $('modes').scrollIntoView();
    checkConnection();
  });
}

for (const button of driveButtons) {
  button.addEventListener('pointerdown', (event) => {
    if (event.button !== 0) return;
    event.preventDefault();
    if (beginHold(button.dataset.direction, event.pointerId)) button.setPointerCapture(event.pointerId);
  });
  for (const type of ['pointerup', 'pointercancel', 'lostpointercapture']) {
    button.addEventListener(type, (event) => {
      if (hold?.input === event.pointerId) stopDrive();
    });
  }
  button.addEventListener('contextmenu', (event) => event.preventDefault());
}

document.addEventListener('keydown', (event) => {
  if (!round || event.altKey || event.ctrlKey || event.metaKey) return;
  const key = event.key.toLowerCase();
  if (!Object.hasOwn(keys, key) && key !== 'escape') return;
  event.preventDefault();
  if (key === 'escape') stopDrive();
  else if (!event.repeat) beginHold(keys[key], key);
});
document.addEventListener('keyup', (event) => {
  if (hold?.input === event.key.toLowerCase()) stopDrive();
});
window.addEventListener('blur', () => { if (hold) stopDrive(); });
document.addEventListener('visibilitychange', () => {
  if (!document.hidden) return;
  stopCamera();
  if (preparingCountdown) countdownCancelled = true;
  if (hold) stopDrive();
});
window.addEventListener('pagehide', () => {
  stopCamera();
  if (preparingCountdown) countdownCancelled = true;
  clearPhotoSelection();
  if (round) {
    hold = null;
    renderHold();
    api({ action: 'drive', token: round.token, sequence: ++round.sequence, direction: 'stop' }, true).catch(() => {});
  }
});
window.addEventListener('pageshow', (event) => {
  if (!event.persisted) return;
  if (round) pulse(true);
  else checkConnection();
});

setInterval(() => { renderTimer(); pulse(); }, 50);
checkConnection();
