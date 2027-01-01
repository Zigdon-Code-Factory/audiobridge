#pragma once

namespace gui_html {

inline const char* HTML_CONTENT = R"html(
<!DOCTYPE html>
<html>
<head>
<meta charset="UTF-8">
<style>
:root {
    --bg: #0f0f14;
    --card: #181822;
    --card-border: #262637;
    --text: #e1e1f0;
    --text-dim: #787896;
    --accent: #6366f1;
    --accent-light: #818cf8;
    --green: #34d399;
    --red: #f87171;
    --yellow: #fbbf24;
    --orange: #fb923c;
    --separator: #232332;
}
* { margin: 0; padding: 0; box-sizing: border-box; }
body {
    background: var(--bg);
    color: var(--text);
    font-family: -apple-system, BlinkMacSystemFont, 'SF Pro Text', system-ui, sans-serif;
    font-size: 15px;
    overflow-y: auto;
    user-select: none;
    -webkit-user-select: none;
}
.header {
    display: flex;
    align-items: baseline;
    justify-content: space-between;
    padding: 20px 28px 12px;
}
.title { font-size: 24px; font-weight: 700; color: var(--accent-light); }
.version { font-size: 13px; color: var(--text-dim); }
.sep { height: 1px; background: var(--separator); margin: 0 24px 12px; }
.card {
    background: var(--card);
    border: 1px solid var(--card-border);
    border-radius: 10px;
    padding: 16px 20px;
    margin: 0 20px 12px;
}
.card-header {
    font-size: 12px;
    font-weight: 600;
    color: var(--text-dim);
    letter-spacing: 0.5px;
    margin-bottom: 10px;
    display: flex;
    justify-content: space-between;
    align-items: center;
}
.card-header .accent { color: var(--accent-light); font-size: 16px; }
.status-row {
    display: flex;
    align-items: center;
    gap: 10px;
}
.status-dot {
    width: 10px; height: 10px;
    border-radius: 50%;
    background: var(--text-dim);
    flex-shrink: 0;
}
.status-dot.green { background: var(--green); }
.status-dot.yellow { background: var(--yellow); }
.status-dot.red { background: var(--red); }
.status-text { font-weight: 600; font-size: 16px; }
.mono { font-family: 'SF Mono', 'Menlo', 'Consolas', monospace; font-size: 14px; }
.dim { color: var(--text-dim); }
.small { font-size: 13px; }
.level-bar {
    height: 6px;
    background: var(--separator);
    border-radius: 3px;
    margin: 12px 0 10px;
    overflow: hidden;
}
.level-fill {
    height: 100%;
    width: 0%;
    border-radius: 3px;
    background: var(--green);
    transition: width 0.15s ease, background-color 0.15s ease;
}
.stats-row {
    font-size: 13px;
    color: var(--text-dim);
    margin-top: 4px;
    font-family: 'SF Mono', 'Menlo', monospace;
}
.client-info {
    font-family: 'SF Mono', 'Menlo', monospace;
    font-size: 14px;
    margin-top: 8px;
}
.server-info {
    font-size: 14px;
    color: var(--text-dim);
    margin-top: 8px;
}
.device-row {
    display: flex;
    align-items: center;
    gap: 12px;
    margin-bottom: 10px;
}
.device-row:last-child { margin-bottom: 0; }
.device-row label {
    font-size: 14px;
    color: var(--text-dim);
    width: 85px;
    flex-shrink: 0;
}
.device-row select, .peer-role {
    background: var(--bg);
    color: var(--text);
    border: 1px solid var(--card-border);
    border-radius: 6px;
    padding: 6px 10px;
    font-size: 13px;
    font-family: inherit;
    outline: none;
    cursor: pointer;
}
.device-row select { flex: 1; padding: 8px 12px; font-size: 14px; }
.device-row select:focus, .peer-role:focus { border-color: var(--accent); }
.device-row select option, .peer-role option { background: var(--bg); color: var(--text); }
input[type=range] {
    -webkit-appearance: none;
    width: 100%;
    height: 8px;
    border-radius: 4px;
    background: var(--separator);
    outline: none;
    margin-top: 6px;
}
input[type=range]::-webkit-slider-thumb {
    -webkit-appearance: none;
    width: 20px; height: 20px;
    border-radius: 50%;
    background: var(--accent);
    cursor: pointer;
    border: none;
}
.pair-request { border-color: var(--yellow); }
.pair-request .card-header { color: var(--yellow); }
.pair-name { margin: 6px 0 4px; font-size: 15px; }
.pair-id { font-family: 'SF Mono', monospace; font-size: 13px; color: var(--text-dim); }
.btn-row { display: flex; gap: 12px; margin-top: 12px; }
.btn {
    padding: 8px 24px;
    border: none;
    border-radius: 6px;
    font-size: 14px;
    font-weight: 600;
    cursor: pointer;
    font-family: inherit;
}
.btn.approve { background: var(--green); color: #0f0f14; }
.btn.approve:hover { filter: brightness(1.1); }
.btn.deny { background: var(--red); color: #0f0f14; }
.btn.deny:hover { filter: brightness(1.1); }
.role-help {
    font-size: 13px;
    color: var(--text-dim);
    margin-bottom: 12px;
    line-height: 1.45;
}
.toggle-row {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 14px;
    padding: 10px 12px;
    margin-bottom: 12px;
    border-radius: 8px;
    background: var(--bg);
    border: 1px solid var(--card-border);
}
.toggle-title { font-size: 14px; font-weight: 600; display: block; }
.toggle-desc { font-size: 12.5px; color: var(--text-dim); margin-top: 2px; line-height: 1.4; }
.switch {
    -webkit-appearance: none;
    appearance: none;
    position: relative;
    width: 42px;
    height: 24px;
    min-width: 42px;
    border-radius: 99px;
    background: var(--separator);
    border: 1px solid var(--card-border);
    cursor: pointer;
    outline: none;
    transition: background 0.15s, border-color 0.15s;
}
.switch::before {
    content: '';
    position: absolute;
    width: 16px;
    height: 16px;
    border-radius: 50%;
    background: var(--text-dim);
    top: 3px;
    left: 3px;
    transition: transform 0.15s, background 0.15s;
}
.switch:checked { background: var(--accent); border-color: var(--accent-light); }
.switch:checked::before { background: #fff; transform: translateX(18px); }
.peer-item {
    display: flex;
    align-items: center;
    gap: 10px;
    padding: 8px 0;
    font-size: 14px;
    border-top: 1px solid var(--separator);
}
.peer-item:first-child { border-top: none; }
.peer-name { flex: 1; min-width: 100px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.peer-id { font-family: 'SF Mono', monospace; font-size: 12px; color: var(--text-dim); }
.peer-age { font-size: 12px; color: var(--text-dim); white-space: nowrap; }
.peer-revoke {
    background: none;
    border: 1px solid var(--card-border);
    color: var(--text-dim);
    border-radius: 4px;
    padding: 4px 10px;
    font-size: 13px;
    cursor: pointer;
    font-family: inherit;
}
.peer-revoke:hover { border-color: var(--red); color: var(--red); }
.log-container {
    font-family: 'SF Mono', 'Menlo', monospace;
    font-size: 12.5px;
    color: var(--text-dim);
    max-height: 260px;
    overflow-y: auto;
    line-height: 1.5;
}
.log-container::-webkit-scrollbar { width: 8px; }
.log-container::-webkit-scrollbar-track { background: transparent; }
.log-container::-webkit-scrollbar-thumb { background: var(--card-border); border-radius: 4px; }
.log-line { white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
.hot { color: var(--red); font-weight: 600; }
</style>
</head>
<body>

<div class="header">
    <span class="title">AudioBridge Server</span>
    <span class="version">macOS v0.4.0</span>
</div>
<div class="sep"></div>

<!-- Status Card -->
<div class="card">
    <div class="status-row">
        <span class="status-dot" id="statusDot"></span>
        <span class="status-text" id="statusText">Waiting for connection</span>
    </div>
    <div id="connectedInfo" style="display:none">
        <div class="client-info" id="clientInfo"></div>
        <div class="level-bar"><div class="level-fill" id="levelFill"></div></div>
        <div class="stats-row" id="statsRow1"></div>
        <div class="stats-row" id="statsRow2"></div>
    </div>
    <div id="disconnectedInfo">
        <div class="server-info" id="serverInfo"></div>
    </div>
    <div class="toggle-row" id="videoSharingRow" style="margin-top:12px;margin-bottom:0">
        <div>
            <label class="toggle-title" for="videoSharing">Video sharing</label>
            <div class="toggle-desc">Allow Admin devices to watch Mac windows and displays. Turning this off stops active streams immediately.</div>
        </div>
        <input class="switch" type="checkbox" role="switch" id="videoSharing">
    </div>
    <p class="role-help" id="videoSharingError" role="alert" style="color:var(--red);margin-top:8px;margin-bottom:0" hidden></p>
</div>

<!-- Audio Devices Card -->
<div class="card">
    <div class="card-header">AUDIO DEVICES</div>
    <div class="device-row">
        <label>Sending:</label>
        <select id="deviceSelect"></select>
    </div>
    <div class="device-row">
        <label>Receiving:</label>
        <select id="outDeviceSelect"></select>
    </div>
</div>

<!-- Jitter Buffer Card -->
<div class="card">
    <div class="card-header">
        <span>JITTER BUFFER</span>
        <span class="accent" id="jitterValue">10 ms</span>
    </div>
    <input type="range" id="jitterSlider" min="0" max="50" value="10">
</div>

<!-- Pair Request Card -->
<div class="card pair-request" id="pairRequestCard" style="display:none">
    <div class="card-header">PAIRING REQUEST</div>
    <div class="pair-name" id="pairRequestName"></div>
    <div class="pair-id" id="pairRequestId"></div>
    <div id="pairCode" style="font-size:28px;letter-spacing:6px;margin:12px 0"></div>
    <p>Compare this code with your phone. Approve only if both codes match. New devices start as Read only.</p>
    <div class="btn-row">
        <button class="btn approve" id="btnApprove">Codes match &mdash; approve</button>
        <button class="btn deny" id="btnDeny">Deny</button>
    </div>
</div>

<!-- Paired Devices & Permissions Card -->
<div class="card">
    <div class="card-header">DEVICES &amp; ACCESS <span class="dim" id="peerCount">(0)</span></div>
    <p class="role-help">Read only: listen and use local phone controls. Admin: watch Mac windows/displays and control Mac media playback. New pairings default to Read only.</p>
    <div class="toggle-row" id="remoteControlRow">
        <div>
            <label class="toggle-title" for="remoteControl">Allow remote control</label>
            <div class="toggle-desc">Admin devices watching a window can also move and click the mouse inside it (requires Accessibility permission). Off: view only.</div>
        </div>
        <input class="switch" type="checkbox" role="switch" id="remoteControl">
    </div>
    <p class="role-help" id="accessError" role="alert" style="color:var(--red)" hidden></p>
    <div id="peerList"><div class="dim small">No paired devices</div></div>
</div>

<!-- Log Card -->
<div class="card">
    <div class="card-header">LOG</div>
    <div class="log-container" id="logContainer">
        <div class="dim">Waiting for events...</div>
    </div>
</div>
<script>
let lastLogCount = 0;
let lastPeerJson = '';
let currentPairId = '';
let currentDeviceIndex = -1;
let currentOutDeviceIndex = -1;
let jitterInitialized = false;

document.getElementById('jitterSlider').addEventListener('input', function() {
    document.getElementById('jitterValue').textContent = this.value + ' ms';
    window._setJitter(this.value);
});

document.getElementById('deviceSelect').addEventListener('change', function() {
    window._selectDevice(String(this.selectedIndex));
});

document.getElementById('outDeviceSelect').addEventListener('change', function() {
    window._selectOutDevice(String(this.selectedIndex));
});

document.getElementById('btnApprove').addEventListener('click', function() {
    if (currentPairId) window._approvePair(currentPairId);
});

document.getElementById('btnDeny').addEventListener('click', function() {
    if (currentPairId) window._denyPair(currentPairId);
});

document.getElementById('videoSharing').addEventListener('change', function() {
    var toggle = this, wanted = toggle.checked;
    var error = document.getElementById('videoSharingError');
    var failed = function() {
        error.textContent = wanted
            ? 'Video sharing could not be turned on, because the setting could not be saved.'
            : 'Video sharing is off for now, but that could not be saved. After a restart it may be on again.';
        error.hidden = false;
        if (wanted) toggle.checked = false;
    };
    Promise.resolve(window._setVideoSharing(wanted ? '1' : '0')).then(function(result) {
        if (!result || result.applied !== true) return failed();
        error.hidden = true;
    }, failed);
});

document.getElementById('remoteControl').addEventListener('change', function() {
    var toggle = this, wanted = toggle.checked;
    applyAccess(window._setRemoteControl(wanted ? '1' : '0'), wanted
        ? 'Remote control could not be allowed, because the setting could not be saved.'
        : 'Remote control is off for now, but that could not be saved. After a restart it is allowed again.',
        function() { if (wanted) toggle.checked = false; });
});

// Shows why a change of the permissions did not last, and calls undo.
function applyAccess(request, failure, undo) {
    var error = document.getElementById('accessError');
    var failed = function() { error.textContent = failure; error.hidden = false; undo(); };
    Promise.resolve(request).then(function(result) {
        if (!result || result.applied !== true) return failed();
        error.hidden = true;
    }, failed);
}

function formatBytes(bytes) {
    if (bytes < 1024) return bytes + ' B';
    if (bytes < 1024 * 1024) return (bytes / 1024).toFixed(1) + ' KB';
    return (bytes / (1024 * 1024)).toFixed(2) + ' MB';
}

function formatUptime(seconds) {
    var h = Math.floor(seconds / 3600);
    var m = Math.floor((seconds % 3600) / 60);
    var s = Math.floor(seconds % 60);
    if (h > 0) return h + 'h ' + String(m).padStart(2,'0') + 'm ' + String(s).padStart(2,'0') + 's';
    if (m > 0) return m + 'm ' + String(s).padStart(2,'0') + 's';
    return s + 's';
}

function formatAge(timestamp) {
    if (!timestamp) return '';
    var age = Math.floor(Date.now() / 1000) - timestamp;
    var days = Math.floor(age / 86400);
    var hours = Math.floor((age % 86400) / 3600);
    if (days > 0) return days + 'd ago';
    return hours + 'h ago';
}

function updateStatusCard(s) {
    var dot = document.getElementById('statusDot');
    var text = document.getElementById('statusText');
    var conn = document.getElementById('connectedInfo');
    var disc = document.getElementById('disconnectedInfo');

    if (!jitterInitialized && typeof s.jitterBufferMs === 'number') {
        jitterInitialized = true;
        document.getElementById('jitterSlider').value = String(s.jitterBufferMs);
        document.getElementById('jitterValue').textContent = s.jitterBufferMs + ' ms';
    }

    var vsToggle = document.getElementById('videoSharing');
    if (vsToggle && document.activeElement !== vsToggle && typeof s.videoSharing === 'boolean') {
        vsToggle.checked = !!s.videoSharing;
    }
    var vsRow = document.getElementById('videoSharingRow');
    if (vsRow) vsRow.style.display = s.windowVideo === false ? 'none' : '';

    var rcToggle = document.getElementById('remoteControl');
    if (rcToggle && document.activeElement !== rcToggle) {
        rcToggle.checked = !!s.remoteControl;
    }
    var rcRow = document.getElementById('remoteControlRow');
    if (rcRow) rcRow.style.display = s.windowVideo === false ? 'none' : '';

    if (s.connected) {
        dot.className = 'status-dot ' + (s.paused ? 'yellow' : 'green');
        text.textContent = s.paused ? 'Paused' : ('Streaming to ' + (s.clientCount || 1) + ((s.clientCount || 1) === 1 ? ' phone' : ' phones'));
        text.style.color = s.paused ? 'var(--yellow)' : 'var(--green)';
        conn.style.display = '';
        disc.style.display = 'none';

        document.getElementById('clientInfo').textContent =
            s.clientName + '  \u2022  ' + s.clientAddress;

        var level = Math.min(s.peakLevel, 1.0);
        var fill = document.getElementById('levelFill');
        fill.style.width = (level * 100) + '%';
        fill.style.background = level > 0.9 ? 'var(--red)' : (level > 0.7 ? 'var(--orange)' : 'var(--green)');

        document.getElementById('statsRow1').textContent =
            s.packetsSent + ' pkts   ' + formatBytes(s.bytesSent) + '   ' +
            s.kbps.toFixed(0) + ' kbps   seq ' + s.sequenceNum;

        var uptimeStr = 'Uptime: ' + formatUptime(s.uptimeSeconds) +
            '   Peak: ' + s.peakLevel.toFixed(3);
        if (s.peakLevel > 0.95) uptimeStr += ' HOT';
        var row2 = document.getElementById('statsRow2');
        row2.textContent = uptimeStr;
        row2.className = 'stats-row' + (s.peakLevel > 0.95 ? ' hot' : '');
    } else {
        dot.className = 'status-dot';
        text.textContent = 'Waiting for connection';
        text.style.color = '';
        conn.style.display = 'none';
        disc.style.display = '';
        document.getElementById('serverInfo').textContent =
            s.serverName + '  \u2022  ' + s.serverMac;
    }
}

function updatePeers(peers) {
    var peerJson = JSON.stringify(peers);
    if (peerJson === lastPeerJson) return;
    lastPeerJson = peerJson;

    var container = document.getElementById('peerList');
    document.getElementById('peerCount').textContent = '(' + peers.length + ')';

    if (!peers.length) {
        container.innerHTML = '<div class="dim small">No paired devices</div>';
        return;
    }

    container.innerHTML = '';
    for (var i = 0; i < peers.length; i++) {
        (function(p) {
            var shortId = p.id.length > 12 ? p.id.substring(0, 12) + '...' : p.id;
            var row = document.createElement('div');
            row.className = 'peer-item';
            row.innerHTML =
                '<span class="peer-name">\u2022 ' + escapeHtml(p.name) + '</span>' +
                '<span class="peer-id">' + escapeHtml(shortId) + '</span>' +
                '<span class="peer-age">' + formatAge(p.lastConnected) + '</span>';

            var roleSelect = document.createElement('select');
            roleSelect.className = 'peer-role';
            roleSelect.setAttribute('aria-label', 'Role for ' + p.name);
            var optReader = document.createElement('option');
            optReader.value = 'reader';
            optReader.textContent = 'Read only';
            var optAdmin = document.createElement('option');
            optAdmin.value = 'admin';
            optAdmin.textContent = 'Admin';
            roleSelect.appendChild(optReader);
            roleSelect.appendChild(optAdmin);
            roleSelect.value = (p.role === 'admin') ? 'admin' : 'reader';
            roleSelect.addEventListener('change', function() {
                var code = (this.value === 'admin' ? '1:' : '0:') + p.id;
                applyAccess(window._setPeerRole(code), 'The role of ' + p.name + ' could not be saved.',
                    function() { lastPeerJson = ''; roleSelect.value = (p.role === 'admin') ? 'admin' : 'reader'; });
            });
            row.appendChild(roleSelect);

            var btn = document.createElement('button');
            btn.className = 'peer-revoke';
            btn.title = 'Revoke pairing';
            btn.textContent = '\u2717';
            btn.addEventListener('click', function() {
                window._revokePeer(p.id);
            });
            row.appendChild(btn);
            container.appendChild(row);
        })(peers[i]);
    }
}

function updateLogs(logs) {
    if (logs.length === lastLogCount) return;
    lastLogCount = logs.length;

    var container = document.getElementById('logContainer');
    var html = '';
    for (var i = 0; i < logs.length; i++) {
        html += '<div class="log-line">' + escapeHtml(logs[i]) + '</div>';
    }
    container.innerHTML = html || '<div class="dim">Waiting for events...</div>';
    container.scrollTop = container.scrollHeight;
}

function updateDeviceList(devices, currentIndex, changed) {
    var sel = document.getElementById('deviceSelect');
    if (!changed && currentDeviceIndex === currentIndex && sel.options.length === devices.length + 1) return;
    currentDeviceIndex = currentIndex;
    sel.innerHTML = '<option>Default Device</option>';
    for (var i = 0; i < devices.length; i++) {
        var opt = document.createElement('option');
        opt.textContent = devices[i];
        sel.appendChild(opt);
    }
    sel.selectedIndex = currentIndex;
}

function updateOutDeviceList(outDevices, currentIndex, changed) {
    var sel = document.getElementById('outDeviceSelect');
    if (!changed && currentOutDeviceIndex === currentIndex && sel.options.length === outDevices.length + 1) return;
    currentOutDeviceIndex = currentIndex;
    sel.innerHTML = '<option>Default Device</option>';
    for (var i = 0; i < outDevices.length; i++) {
        var opt = document.createElement('option');
        opt.textContent = outDevices[i];
        sel.appendChild(opt);
    }
    sel.selectedIndex = currentIndex;
}

function updatePairRequest(pr) {
    var card = document.getElementById('pairRequestCard');
    if (pr.pending) {
        currentPairId = pr.clientId;
        document.getElementById('pairCode').textContent = pr.code;
        document.getElementById('pairRequestName').textContent =
            '"' + pr.clientName + '" wants to connect';
        document.getElementById('pairRequestId').textContent =
            'ID: ' + (pr.clientId.length > 20 ? pr.clientId.substring(0, 20) + '...' : pr.clientId);
        card.style.display = '';
    } else {
        card.style.display = 'none';
        currentPairId = '';
    }
}

function showPairRequest(clientId, name, code) {
    document.getElementById('pairCode').textContent = code;
    currentPairId = clientId;
    document.getElementById('pairRequestName').textContent =
        '"' + name + '" wants to connect';
    document.getElementById('pairRequestId').textContent =
        'ID: ' + (clientId.length > 20 ? clientId.substring(0, 20) + '...' : clientId);
    document.getElementById('pairRequestCard').style.display = '';
}

function revokePeer(clientId) {
    window._revokePeer(clientId);
}

function escapeHtml(s) {
    var d = document.createElement('div');
    d.textContent = s;
    return d.innerHTML;
}

async function tick() {
    try {
        var result = await window._tick();
        var s = (typeof result === 'string') ? JSON.parse(result) : result;
        updateStatusCard(s);
        updatePairRequest(s.pairRequest);
        updatePeers(s.peers);
        updateLogs(s.logs);
        updateDeviceList(s.devices || [], s.currentDeviceIndex || 0, s.devicesChanged);
        updateOutDeviceList(s.outDevices || [], s.currentOutDeviceIndex || 0, s.outDevicesChanged);
    } catch(e) {
        console.error('tick error:', e);
    }
}

setInterval(tick, 50);
</script>

</body>
</html>
)html";

} // namespace gui_html
