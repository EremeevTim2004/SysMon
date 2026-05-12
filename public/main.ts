interface ProcessData {
    pid: number;
    name: string;
    cpu_percent: number;
    memory_percent: number;
    memory_kb: number;
}

interface SystemStats {
    cpu_percent: number;
    memory_total: number;
    memory_used: number;
    memory_percent: number;
    load_avg_1: number;
    load_avg_5: number;
    load_avg_15: number;
    processes: ProcessData[];
}

function updateUI(data: SystemStats): void {
    // CPU
    const cpuBar = document.getElementById('cpu-bar')!;
    const cpuText = document.getElementById('cpu-text')!;
    cpuBar.style.width = data.cpu_percent.toFixed(1) + '%';
    cpuText.textContent = data.cpu_percent.toFixed(1) + '%';

    // Memory
    const memBar = document.getElementById('mem-bar')!;
    const memText = document.getElementById('mem-text')!;
    const memPercent = data.memory_percent;
    memBar.style.width = memPercent.toFixed(1) + '%';
    memText.textContent = memPercent.toFixed(1) + '%' +
        ` (${formatMemory(data.memory_used)} / ${formatMemory(data.memory_total)})`;

    // Load averages
    document.getElementById('load1')!.textContent = data.load_avg_1.toFixed(2);
    document.getElementById('load5')!.textContent = data.load_avg_5.toFixed(2);
    document.getElementById('load15')!.textContent = data.load_avg_15.toFixed(2);

    // Processes table
    const tbody = document.querySelector('#proc-table tbody')!;
    tbody.innerHTML = '';
    for (const proc of data.processes) {
        const row = document.createElement('tr');
        row.innerHTML = `
            <td>${proc.pid}</td>
            <td>${escapeHtml(proc.name)}</td>
            <td>${proc.cpu_percent.toFixed(1)}%</td>
            <td>${proc.memory_percent.toFixed(1)}%</td>
            <td>${formatMemory(proc.memory_kb)}</td>`;
        tbody.appendChild(row);
    }
}

function formatMemory(kb: number): string {
    if (kb > 1048576) return (kb / 1048576).toFixed(1) + ' GB';
    if (kb > 1024) return (kb / 1024).toFixed(1) + ' MB';
    return kb + ' kB';
}

function escapeHtml(text: string): string {
    const div = document.createElement('div');
    div.appendChild(document.createTextNode(text));
    return div.innerHTML;
}

function connectWebSocket(): void {
    const ws = new WebSocket(`ws://${location.host}/ws`);
    ws.onmessage = (event: MessageEvent) => {
        try {
            const stats: SystemStats = JSON.parse(event.data);
            updateUI(stats);
        } catch (e) {
            console.error('JSON parse error', e);
        }
    };
    ws.onclose = () => {
        console.log('WebSocket disconnected, reconnecting in 2s...');
        setTimeout(connectWebSocket, 2000);
    };
    ws.onerror = (err) => {
        console.error('WebSocket error', err);
        ws.close();
    };
}

document.addEventListener('DOMContentLoaded', () => {
    connectWebSocket();
});