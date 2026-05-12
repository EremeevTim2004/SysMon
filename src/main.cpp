#include "crow_all.h"
#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <chrono>
#include <thread>
#include <mutex>
#include <dirent.h>
#include <unistd.h>
#include <sys/types.h>
#include <boost/asio.hpp>
#include <boost/asio/steady_timer.hpp>

// ============================ Глобальные данные ============================
std::string g_currentStatsJson = "{}";
std::mutex g_statsMutex;

std::set<crow::websocket::connection*> g_wsConnections;
std::mutex g_wsMutex;

// ============================ Сбор системной статистики ====================
struct ProcessInfo {
    int pid;
    std::string name;
    float cpuPercent;
    float memPercent;
    unsigned long memKb;   // resident set size
};

// Предыдущие значения для расчёта CPU% процесса
struct ProcessPrev {
    unsigned long long totalCpuTicks; // utime + stime + cutime + cstime
    std::chrono::steady_clock::time_point timestamp;
};

std::map<int, ProcessPrev> g_prevProcessCpu;
std::mutex g_procMutex;   // для защиты g_prevProcessCpu (используется только в collector)

// Чтение одного целочисленного поля из /proc/meminfo
unsigned long readMeminfoField(const std::string& field) {
    std::ifstream meminfo("/proc/meminfo");
    std::string line;
    while (std::getline(meminfo, line)) {
        if (line.rfind(field, 0) == 0) {
            std::istringstream iss(line);
            std::string dummy;
            unsigned long val;
            iss >> dummy >> val;
            return val; // kB
        }
    }
    return 0;
}

// Разбор /proc/stat для общего CPU
bool readCpuTimes(unsigned long long& total, unsigned long long& idle) {
    std::ifstream stat("/proc/stat");
    std::string line;
    if (!std::getline(stat, line)) return false;
    std::istringstream iss(line);
    std::string cpu;
    iss >> cpu;
    if (cpu != "cpu") return false;
    unsigned long long u, n, s, i, w, irq, sirq, steal, guest, gn;
    if (!(iss >> u >> n >> s >> i >> w >> irq >> sirq >> steal >> guest >> gn)) return false;
    idle = i + w; // стандартная трактовка idle = idle + iowait
    total = u + n + s + i + w + irq + sirq + steal + guest + gn;
    return true;
}

// Сбор информации о процессах с расчётом CPU за интервал
std::vector<ProcessInfo> collectProcesses(unsigned long totalMemKb) {
    std::vector<ProcessInfo> procs;
    DIR* dir = opendir("/proc");
    if (!dir) return procs;

    long pageSize = sysconf(_SC_PAGESIZE);
    auto now = std::chrono::steady_clock::now();

    struct dirent* entry;
    while ((entry = readdir(dir)) != nullptr) {
        if (entry->d_type != DT_DIR) continue;
        int pid = 0;
        try {
            pid = std::stoi(entry->d_name);
        } catch (...) {
            continue;
        }

        // Чтение /proc/[pid]/stat
        std::string statPath = "/proc/" + std::to_string(pid) + "/stat";
        std::ifstream statFile(statPath);
        if (!statFile) continue;
        std::string statLine;
        std::getline(statFile, statLine);
        // Разбор comm и utime, stime, cutime, cstime...
        auto parenClose = statLine.find(')');
        if (parenClose == std::string::npos) continue;
        std::string comm = statLine.substr(1, parenClose - 1); // без скобок
        std::istringstream rest(statLine.substr(parenClose + 2));
        std::string state;
        rest >> state; // state
        unsigned long long ppid, pgrp, session, tty_nr, tpgid, flags, minflt, cminflt, majflt, cmajflt;
        unsigned long long utime, stime, cutime, cstime;
        // Пропускаем поля до 13-го включительно, затем читаем utime, stime...
        // Формат: pid comm state ppid pgrp session tty_nr tpgid flags minflt cminflt majflt cmajflt utime stime cutime cstime ...
        rest >> ppid >> pgrp >> session >> tty_nr >> tpgid >> flags >> minflt >> cminflt >> majflt >> cmajflt;
        rest >> utime >> stime >> cutime >> cstime;
        if (rest.fail()) continue; // не хватило полей

        unsigned long long totalTicks = utime + stime + cutime + cstime;
        float cpuPercent = 0.0f;

        {
            std::lock_guard<std::mutex> lock(g_procMutex);
            auto it = g_prevProcessCpu.find(pid);
            if (it != g_prevProcessCpu.end()) {
                auto elapsed = std::chrono::duration<double>(now - it->second.timestamp).count();
                if (elapsed > 0.001) {
                    long long diffTicks = totalTicks - it->second.totalCpuTicks;
                    // ticks -> проценты: кол-во ядер * sysconf(_SC_CLK_TCK) * elapsed
                    double seconds = elapsed;
                    long clkTck = sysconf(_SC_CLK_TCK);
                    double cpuFraction = (double)diffTicks / (clkTck * seconds);
                    cpuPercent = cpuFraction * 100.0f; // можно превышать 100% на многоядерных системах
                }
                // обновляем
                it->second.totalCpuTicks = totalTicks;
                it->second.timestamp = now;
            } else {
                g_prevProcessCpu[pid] = {totalTicks, now};
            }
        }

        // Память: /proc/[pid]/statm
        unsigned long residentPages = 0;
        std::string statmPath = "/proc/" + std::to_string(pid) + "/statm";
        std::ifstream statmFile(statmPath);
        if (statmFile) {
            statmFile >> residentPages; // size, второе поле не нужно
            residentPages >> residentPages;
        }
        unsigned long residentKb = residentPages * pageSize / 1024;

        float memPercent = (totalMemKb > 0) ? (100.0f * residentKb / totalMemKb) : 0.0f;

        procs.push_back({pid, comm, cpuPercent, memPercent, residentKb});
    }
    closedir(dir);

    // Сортировка по CPU% (по убыванию), вернуть топ-15
    std::sort(procs.begin(), procs.end(),
              [](const ProcessInfo& a, const ProcessInfo& b) { return a.cpuPercent > b.cpuPercent; });
    if (procs.size() > 15) procs.resize(15);
    return procs;
}

// Основной сбор и формирование JSON
std::string buildStatsJson() {
    unsigned long long totalJiffies1, idleJiffies1;
    if (!readCpuTimes(totalJiffies1, idleJiffies1)) return "{}";
    auto t1 = std::chrono::steady_clock::now();

    // Задержка 100 мс для измерения diff (опционально, можно запомнить предыдущий снимок)
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    unsigned long long totalJiffies2, idleJiffies2;
    if (!readCpuTimes(totalJiffies2, idleJiffies2)) return "{}";
    auto t2 = std::chrono::steady_clock::now();

    double elapsed = std::chrono::duration<double>(t2 - t1).count();
    double totalDiff = totalJiffies2 - totalJiffies1;
    double idleDiff = idleJiffies2 - idleJiffies1;
    float cpuPercent = 0.0f;
    if (totalDiff > 0.0 && elapsed > 0.001)
        cpuPercent = (float)(100.0 * (1.0 - idleDiff / totalDiff));

    unsigned long memTotal = readMeminfoField("MemTotal:");
    unsigned long memAvailable = readMeminfoField("MemAvailable:");
    unsigned long memUsed = memTotal - memAvailable;
    float memPercent = (memTotal > 0) ? (100.0f * memUsed / memTotal) : 0.0f;

    // Load averages
    float load1 = 0, load5 = 0, load15 = 0;
    std::ifstream loadavg("/proc/loadavg");
    if (loadavg) loadavg >> load1 >> load5 >> load15;

    auto procs = collectProcesses(memTotal);

    // Формируем JSON вручную (для простоты)
    std::ostringstream json;
    json.precision(2);
    json << std::fixed;
    json << "{\n";
    json << "  \"cpu_percent\": " << cpuPercent << ",\n";
    json << "  \"memory_total\": " << memTotal << ",\n";
    json << "  \"memory_used\": " << memUsed << ",\n";
    json << "  \"memory_percent\": " << memPercent << ",\n";
    json << "  \"load_avg_1\": " << load1 << ",\n";
    json << "  \"load_avg_5\": " << load5 << ",\n";
    json << "  \"load_avg_15\": " << load15 << ",\n";
    json << "  \"processes\": [\n";
    for (size_t i = 0; i < procs.size(); ++i) {
        const auto& p = procs[i];
        json << "    {\"pid\": " << p.pid
             << ", \"name\": \"" << p.name << "\""
             << ", \"cpu_percent\": " << p.cpuPercent
             << ", \"memory_percent\": " << p.memPercent
             << ", \"memory_kb\": " << p.memKb << "}";
        if (i != procs.size() - 1) json << ",";
        json << "\n";
    }
    json << "  ]\n}";
    return json.str();
}

// ============================ Рассылка по WebSocket =========================
void broadcastStats(const std::string& json) {
    std::lock_guard<std::mutex> lock(g_wsMutex);
    for (crow::websocket::connection* conn : g_wsConnections) {
        conn->send_text(json);
    }
}

// ============================ Настройка Crow + WebSocket ====================
int main() {
    crow::SimpleApp app;

    // Отдача статики из папки public/
    app.route_dynamic("/")([]{
        return crow::response(std::ifstream("public/index.html"));
    });
    app.route_dynamic("/style.css")([]{
        return crow::response(std::ifstream("public/style.css"));
    });
    app.route_dynamic("/main.js")([]{
        crow::response res(std::ifstream("public/main.js"));
        res.add_header("Content-Type", "application/javascript");
        return res;
    });

    // WebSocket точка
    CROW_WEBSOCKET_ROUTE(app, "/ws")
        .onopen([&](crow::websocket::connection& conn){
            {
                std::lock_guard<std::mutex> lock(g_wsMutex);
                g_wsConnections.insert(&conn);
            }
            // Отправить последние данные сразу при подключении
            std::string json;
            {
                std::lock_guard<std::mutex> lock(g_statsMutex);
                json = g_currentStatsJson;
            }
            if (!json.empty() && json != "{}") {
                conn.send_text(json);
            }
        })
        .onclose([&](crow::websocket::connection& conn, const std::string& reason){
            std::lock_guard<std::mutex> lock(g_wsMutex);
            g_wsConnections.erase(&conn);
        })
        .onmessage([](crow::websocket::connection& conn, const std::string& data, bool is_binary){
            // не используем входящие сообщения
        });

    // Запуск сборщика статистики в отдельном потоке
    std::atomic<bool> running{true};
    std::thread collector([&](){
        // Получаем io_service из Crow (требуется для таймера)
        auto& io = app.get_io_service();
        boost::asio::steady_timer timer(io);
        std::function<void(const boost::system::error_code&)> tick =
            [&](const boost::system::error_code& ec) {
                if (!running || ec == boost::asio::error::operation_aborted) return;

                std::string json = buildStatsJson();
                {
                    std::lock_guard<std::mutex> lock(g_statsMutex);
                    g_currentStatsJson = json;
                }
                broadcastStats(json);

                // планируем следующий сбор через 1 секунду (без накопления погрешности)
                timer.expires_after(std::chrono::milliseconds(1000));
                timer.async_wait(tick);
            };

        // первый запуск
        boost::system::error_code ec;
        timer.expires_after(std::chrono::milliseconds(1000));
        timer.async_wait(tick);
        io.run(); // этот вызов блокирует поток, пока не stop или работа не закончится
    });

    // Запуск Crow (блокирует основной поток)
    app.port(8080).multithreaded().run();

    running = false;
    // Остановим io, если ещё работает
    app.get_io_service().stop();
    if (collector.joinable()) collector.join();
    return 0;
}