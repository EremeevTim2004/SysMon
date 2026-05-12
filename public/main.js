"use strict";
function updateUI(data) {
    var cpuBar = document.getElementById('cpu-bar');
    var cpuText = document.getElementById('cpu-text');
    cpuBar.style.width = data.cpu_percent.toFixed(1) + '%';
    cpuText.textContent = data.cpu_percent.toFixed(1) + '%';
    var memBar = document.getElementById('mem-bar');
    var memText = document.getElementById('mem-text');
    var memPercent = data.memory_percent;
    memBar.style.width = memPercent.toFixed(1) + '%';
    memText.textContent = memPercent.toFixed(1) + '%' +
        (' (' + formatMemory(data.memory_used) + ' / ' + formatMemory(data.memory_total) + ')');
    document.getElementById('load1').textContent = data.load_avg_1.toFixed(2);
    document.getElementById('load5').textContent = data.load_avg_5.toFixed(2);
    document.getElementById('load15').textContent = data.load_avg_15.toFixed(2);
    var tbody = document.querySelector('#proc-table tbody');
    tbody.innerHTML = '';
    for (var i = 0; i < data.processes.length; i++) {
        var proc = data.processes[i];
        var row = document.createElement('tr');
        row.innerHTML = '<td>' + proc.pid + '</td>' +
            '<td>' + escapeHtml(proc.name) + '</td>' +
            '<td>' + proc.cpu_percent.toFixed(1) + '%</td>' +
            '<td>' + proc.memory_percent.toFixed(1) + '%</td>' +
            '<td>' + formatMemory(proc.memory_kb) + '</td>';
        tbody.appendChild(row);
    }
}
function formatMemory(kb) {
    if (kb > 1048576) return (kb / 1048576).toFixed(1) + ' GB';
    if (kb > 1024) return (kb / 1024).toFixed(1) + ' MB';
    return kb + ' kB';
}
function escapeHtml(text) {
    var div = document.createElement('div');
    div.appendChild(document.createTextNode(text));
    return div.innerHTML;
}
function connectWebSocket() {
    var ws = new WebSocket('ws://' + location.host + '/ws');
    ws.onmessage = function (event) {
        try {
            var stats = JSON.parse(event.data);
            updateUI(stats);
        } catch (e) {
            console.error('JSON parse error', e);
        }
    };
    ws.onclose = function () {
        console.log('WebSocket disconnected, reconnecting in 2s...');
        setTimeout(connectWebSocket, 2000);
    };
    ws.onerror = function (err) {
        console.error('WebSocket error', err);
        ws.close();
    };
}
document.addEventListener('DOMContentLoaded', function () {
    connectWebSocket();
});