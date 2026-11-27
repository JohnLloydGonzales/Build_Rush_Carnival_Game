'use strict';

const $ = id => document.getElementById(id);
let session = sessionStorage.getItem('buildrush-admin-session') || '';
let setupRequired = false;
const accountEndpoint = '/api/admin-account';
let active;
let registrations = [];
let selected = '';
let statusBusy = false;
const roundTimeForm = $('round-time-form');
let roundTimeDirty = false;

roundTimeForm.addEventListener('input', () => { roundTimeDirty = true; });
roundTimeForm.addEventListener('submit', async event => {
  event.preventDefault();
  const form = Object.fromEntries(new FormData(roundTimeForm));
  const controls = [...roundTimeForm.elements];
  controls.forEach(control => { control.disabled = true; });
  try {
    await request({ action: 'set-round-times', ...form });
    roundTimeDirty = false;
    $('round-time-message').textContent = 'Saved for future rounds.';
  } catch (error) {
    $('round-time-message').textContent = error.message;
  } finally {
    controls.forEach(control => { control.disabled = false; });
  }
});
let listBusy = false;
let calling = false;
let deadline = 0;
let displayedPhotoId = 0;
let sortByScore = false;
let deletingData = false;
let listRevision = 0;
const privacyNoticeVersion = 1;

function message(text = '') {
  $('admin-message').textContent = text;
  $('admin-message').hidden = !text;
}

async function request(fields, path = '/api/booth', download = false) {
  const sentSession = session;
  const timeout = fields.action === 'delete-player-data' ? 60000 : path === accountEndpoint ? 30000 : 5000;
  const response = await fetch(path, {
    method: 'POST', cache: 'no-store', signal: AbortSignal.timeout(timeout),
    headers: { 'X-BuildRush': 'controller' }, body: new URLSearchParams({ ...fields, session }),
  });
  if (download && response.ok) return response.blob();
  const data = await response.json();
  if (!response.ok) {
    if (response.status === 403 && path !== accountEndpoint && sentSession === session) signOut();
    throw new Error(data.error || 'The truck rejected the request.');
  }
  return data;
}

function signOut() {
  roundTimeDirty = false;
  session = '';
  active = null;
  registrations = [];
  selected = '';
  sortByScore = false;
  $('sort-scores').setAttribute('aria-pressed', 'false');
  sessionStorage.removeItem('buildrush-admin-session');
  $('dashboard').hidden = true;
  $('sign-in').hidden = false;
  $('admin-password').value = '';
  $('registrations').replaceChildren();
  $('latest-result').textContent = 'No scored rounds yet.';
  displayedPhotoId = 0;
  $('admin-photo').removeAttribute('src');
  $('admin-photo').hidden = true;
  $('queue-search').value = '';
}

function displayTime() {
  if (!active || active.state !== 'playing') { $('admin-timer').textContent = '--'; return; }
  const seconds = Math.max(0, Math.ceil((deadline - performance.now()) / 1000));
  $('admin-timer').textContent = active.durationMs ? `${Math.floor(seconds / 60)}:${String(seconds % 60).padStart(2, '0')}` : 'FREE';
}

async function refreshStatus() {
  if (!session || statusBusy) return;
  statusBusy = true;
  const currentSession = session;
  try {
    const next = await request({ action: 'status' });
    if (session !== currentSession) return;
    const changed = !active || active.state !== next.state || active.player?.id !== next.player?.id;
    const finished = active?.state === 'tally' && (next.state !== 'tally' || next.player?.id !== active.player?.id);
    active = next;
    $('round-time-settings').hidden = !next.roundTimes;
    if (next.roundTimes && !roundTimeDirty) {
      for (const [mode, seconds] of Object.entries(next.roundTimes)) {
        const field = roundTimeForm.elements.namedItem(mode);
        if (field && field.value !== String(seconds)) field.value = seconds;
      }
    }
    deadline = performance.now() + next.remainingMs;
    $('active-player').textContent = next.player ? `${next.player.name} · ${next.player.student}` : 'No approved player';
    $('active-state').textContent = { idle: 'Approve a waiting player.', approved: 'Approved · waiting for the player to start', playing: 'Round in progress', tally: 'Round ended · ready to record', interrupted: 'Drive interrupted. Return this player to the queue to free the truck.' }[next.state];
    $('release').hidden = !['approved', 'interrupted', 'tally'].includes(next.state);
    $('ai-review').hidden = next.state !== 'tally';
    const scorerMessage = {
      offline: 'AI scorer offline. Start the scoring worker on the booth laptop.',
      ready: 'AI scorer connected.',
      scoring: 'AI scorer is processing the finish photo.',
      retake: 'AI scorer requested a new photo.',
    }[next.vision] || 'AI scorer status unavailable.';
    if ($('scorer-status').textContent !== scorerMessage) $('scorer-status').textContent = scorerMessage;
    displayTime();
    if (changed) renderList();
    if (finished) refreshList();
    await refreshFinishPhoto(next, currentSession);
  } catch (error) {
    message(error.message);
  } finally {
    statusBusy = false;
  }
}

async function refreshFinishPhoto(turn, currentSession) {
  const image = $('admin-photo');
  if (turn.state !== 'tally' || !turn.photoSubmitted) {
    displayedPhotoId = 0;
    image.removeAttribute('src');
    image.hidden = true;
    $('photo-status').textContent = turn.vision === 'retake' ? 'Waiting for a replacement finish photo.'
      : 'Waiting for the player’s finish-zone photo.';
    return;
  }
  $('photo-status').textContent = turn.vision === 'scoring' ? 'AI is processing the finish photo.' : 'Photo received. Waiting for the AI scorer to connect.';
  if (displayedPhotoId === turn.photoId) return;
  displayedPhotoId = 0;
  image.removeAttribute('src');
  image.hidden = true;
  const {image: jpeg, photoId} = await request({ action: 'photo-review', ticket: turn.player.id });
  if (session !== currentSession || active !== turn || photoId !== turn.photoId) return;
  image.src = 'data:image/jpeg;base64,' + jpeg;
  image.hidden = false;
  displayedPhotoId = photoId;
}

function waiting(row) {
  return !row.result && row.player.consentAt && row.player.consentVersion === privacyNoticeVersion
    && row.player.id !== active?.player?.id;
}

function updateSelection(rows) {
  const waitingRows = rows.filter(waiting);
  const chosen = waitingRows.find(row => row.player.id === selected) || waitingRows[0];
  selected = chosen?.player.id || '';
  $('call-next').disabled = !chosen || calling || active?.state !== 'idle';
  $('selected-player').textContent = chosen ? `Selected · ${chosen.player.name} · ${chosen.player.student}${active?.state === 'interrupted' ? ' · Return the current player to the queue first.' : ''}` : 'No waiting player selected';
}

function resultSummary(result) {
  const mode = result.mode === 'classic' ? 'Classic' : 'Challenge';
  const outcome = result.mode === 'classic' ? `${result.score} points`
    : result.outcome === 'won' ? 'Target matched' : 'Target not matched';
  const [sand, rock, brick] = result.counts ?? [];
  const tally = result.counts ? `Sand ${sand}, Rock ${rock}, Brick ${brick} (${sand + rock + brick} total)` : null;
  return [mode, tally, outcome, result.prize].filter(Boolean).join(' · ');
}

function renderLatestResult() {
  const latest = registrations.reduce((newest, row) => {
    if (!['classic', 'challenge'].includes(row.result?.mode)) return newest;
    return !newest || row.result.saved_at >= newest.result.saved_at ? row : newest;
  }, null);
  const text = latest ? `${latest.player.name} · ${resultSummary(latest.result)}` : 'No scored rounds yet.';
  if ($('latest-result').textContent !== text) $('latest-result').textContent = text;
}

function renderList() {
  renderLatestResult();
  const rows = [...registrations].sort((a, b) => Number(Boolean(waiting(b))) - Number(Boolean(waiting(a)))
    || Number(Boolean(a.result)) - Number(Boolean(b.result))
    || a.player.queueOrder - b.player.queueOrder || a.player.registeredAt - b.player.registeredAt
    || a.player.id.localeCompare(b.player.id));
  const positions = new Map(rows.filter(waiting).map((row, index) => [row.player.id, index + 1]));
  if (sortByScore) {
    rows.sort((a, b) => (b.result?.score ?? -1) - (a.result?.score ?? -1));
  }
  const canDelete = active?.state === 'idle' && !deletingData;
  $('delete-all-player-data').disabled = !canDelete || !registrations.length;
  const query = $('queue-search').value.trim().toLowerCase();
  const matches = rows.filter(({player}) => `${player.name} ${player.student}`.toLowerCase().includes(query));
  updateSelection(matches);
  $('queue-summary').textContent = `${registrations.length} registered · ${positions.size} waiting${query ? ` · ${matches.length} matched` : ''}`;
  const list = $('registrations');
  list.replaceChildren();
  if (!matches.length) list.textContent = query ? 'No matching players.' : 'No registrations yet.';
  for (const {player, result} of matches) {
    const row = document.createElement('div');
    row.className = 'booth-row';
    const name = document.createElement('strong');
    name.textContent = `${player.name} · ${player.student}`;
    const detail = document.createElement('span');
    const turn = active?.player?.id === player.id;
    detail.textContent = result ? result.mode === 'practice' ? 'Practice completed' : resultSummary(result)
      : turn ? 'Current turn' : positions.has(player.id) ? `Waiting #${positions.get(player.id)} · ${new Date(player.registeredAt * 1000).toLocaleTimeString()}` : 'Waiting for privacy consent';
    row.append(name, detail);
    if (positions.has(player.id)) {
      const control = document.createElement('label');
      control.className = 'queue-select';
      const radio = document.createElement('input');
      radio.type = 'radio';
      radio.name = 'next-player';
      radio.value = player.id;
      radio.checked = selected === player.id;
      radio.setAttribute('aria-label', `Select ${player.name}, ${player.student}`);
      radio.addEventListener('change', () => { selected = player.id; updateSelection(matches); });
      control.append(radio, document.createTextNode(' Select'));
      row.append(control);
    }
    const privacy = document.createElement('small');
    privacy.textContent = player.consentAt ? `Consent v${player.consentVersion} · ${new Date(player.consentAt * 1000).toLocaleString()}` : 'No consent record';
    const remove = document.createElement('button');
    remove.type = 'button';
    remove.className = 'button secondary';
    remove.textContent = 'Delete data';
    remove.setAttribute('aria-label', `Delete data for ${player.name}`);
    remove.disabled = !canDelete;
    remove.addEventListener('click', () => deletePlayerData(player));
    const actions = document.createElement('div');
    actions.className = 'booth-data-actions';
    actions.append(privacy, remove);
    row.append(actions);
    list.append(row);
  }
}

async function refreshList() {
  if (!session || listBusy || active?.state === 'playing') return;
  listBusy = true;
  const currentSession = session;
  const revision = listRevision;
  try {
    const rows = await request({ action: 'list' });
    if (session === currentSession && revision === listRevision && JSON.stringify(rows) !== JSON.stringify(registrations)) { registrations = rows; renderList(); }
  } catch (error) { message(error.message); }
  finally { listBusy = false; }
}

async function changeTurn(action, ticket) {
  try { await request({ action, ticket }); message(); await refreshStatus(); }
  catch (error) { message(error.message); }
}

async function deletePlayerData(player) {
  if (deletingData || active?.state !== 'idle') return;
  const confirmMessage = player
    ? `Permanently delete the registration and results for ${player.name} from this device?`
    : 'Permanently delete all player registrations and results from this device? Downloaded copies must be deleted separately.';
  if (!window.confirm(confirmMessage)) return;
  deletingData = true;
  renderList();
  try {
    await request(player ? { action: 'delete-player', ticket: player.id }
      : { action: 'delete-player-data', confirmation: 'DELETE' });
    listRevision++;
    registrations = player ? registrations.filter(row => row.player.id !== player.id) : [];
    message(player ? 'Player data deleted from this device.' : 'All player data deleted from this device.');
  } catch (error) {
    message(error.message);
  } finally {
    deletingData = false;
    renderList();
    refreshList();
  }
}

async function signIn() {
  await request({ action: 'status' });
  sessionStorage.setItem('buildrush-admin-session', session);
  $('admin-password').value = '';
  $('sign-in').hidden = true;
  $('dashboard').hidden = false;
  message();
  await refreshStatus();
  await refreshList();
}

async function prepareAccountForm() {
  const status = await request({ action: 'status' }, accountEndpoint);
  setupRequired = status.setupRequired;
  $('auth-title').textContent = setupRequired ? 'CREATE ADMIN ACCOUNT' : 'BOOTH SIGN-IN';
  $('auth-submit').textContent = setupRequired ? 'Create account' : 'Sign in';
  $('auth-submit').disabled = false;
  const password = $('admin-password');
  password.autocomplete = setupRequired ? 'new-password' : 'current-password';
  password.minLength = setupRequired ? 12 : 0;
  const help = $('account-help');
  help.hidden = !setupRequired;
  help.textContent = status.physicalSetup
    ? 'Choose a username and a password of at least 12 characters. Hold the ESP32 BOOT button while pressing Create account.'
    : 'Choose a username and a password of at least 12 characters.';
}

$('login').addEventListener('submit', async event => {
  event.preventDefault();
  const submit = $('auth-submit');
  if (submit.disabled) return;
  submit.disabled = true;
  try {
    const data = await request({
      action: setupRequired ? 'setup' : 'login',
      username: $('admin-username').value,
      password: $('admin-password').value,
    }, accountEndpoint);
    session = data.session;
    await prepareAccountForm();
    await signIn();
  } catch (error) {
    signOut();
    message(error.message);
  } finally {
    submit.disabled = false;
  }
});
$('sign-out').addEventListener('click', async () => {
  try { await request({ action: 'logout' }, accountEndpoint); message(); }
  catch (error) { message(error.message); }
  finally { signOut(); }
});
$('refresh').addEventListener('click', refreshList);
$('sort-scores').addEventListener('click', () => {
  sortByScore = !sortByScore;
  $('sort-scores').setAttribute('aria-pressed', String(sortByScore));
  renderList();
});
$('delete-all-player-data').addEventListener('click', () => deletePlayerData());
$('queue-search').addEventListener('input', () => {
  $('registrations').scrollTop = 0;
  renderList();
});
$('call-next').addEventListener('click', async () => {
  if (!selected || calling || active?.state !== 'idle') return;
  calling = true;
  $('call-next').disabled = true;
  try { await changeTurn('approve', selected); }
  finally { calling = false; renderList(); }
});
$('release').addEventListener('click', () => { if (active?.player) changeTurn('release', active.player.id); });
$('export').addEventListener('click', async () => {
  try {
    const url = URL.createObjectURL(await request({}, '/api/records', true));
    const link = document.createElement('a');
    link.href = url;
    link.download = 'buildrush-records.jsonl';
    document.body.append(link);
    link.click();
    link.remove();
    setTimeout(() => URL.revokeObjectURL(url), 30000);
  } catch (error) { message(error.message); }
});
async function initializeAccount() {
  try {
    await prepareAccountForm();
    if (session) await signIn();
  } catch (error) {
    signOut();
    message(error.message);
  }
}
initializeAccount();
setInterval(refreshStatus, 1400);
setInterval(displayTime, 200);
setInterval(refreshList, 6000);
