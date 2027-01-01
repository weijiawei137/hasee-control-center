// ec.cpp - EC 端口访问实现
#include "ec.h"
#include <stdlib.h>
#include <wchar.h>

#define EC_SC   0x66
#define EC_DATA 0x62
#define CMD_RD  0x80
#define CMD_WR  0x81
#define CMD_FAN_INFO 0x9E
#define CMD_FAN_DUTY 0x99

Ec::Ec() : dll_(NULL), in_(NULL), out_(NULL), ok_(false), lastTemp_(0), hasLastTemp_(false) {}

Ec::~Ec() {
    if (dll_) { FreeLibrary(dll_); dll_ = NULL; }
}

bool Ec::init(wchar_t* err, int errCap) {
    if (ok_) return true;
    if (err && errCap > 0) err[0] = 0;

    wchar_t path[MAX_PATH] = { 0 };
    DWORD n = GetModuleFileNameW(NULL, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        if (err) wcsncpy(err, L"无法获取程序路径", errCap - 1);
        return false;
    }
    wchar_t* slash = wcsrchr(path, L'\\');
    if (slash) slash[1] = 0; else path[0] = 0;
    wcscat(path, L"ClevoEcInfo.dll");

    dll_ = LoadLibraryW(path);
    if (!dll_) {
        if (err) _snwprintf(err, errCap - 1, L"无法加载 ClevoEcInfo.dll（错误码 %lu），请确认它与本程序在同一目录。", GetLastError());
        return false;
    }
    InitIo_t initIo = (InitIo_t)GetProcAddress(dll_, "InitIo");
    if (!initIo) {
        if (err) wcsncpy(err, L"ClevoEcInfo.dll 缺少 InitIo 接口。", errCap - 1);
        FreeLibrary(dll_); dll_ = NULL;
        return false;
    }
    if (initIo() != 1) {
        if (err) wcsncpy(err, L"EC 端口初始化失败（InitIo 返回错误）。请确认已安装 NTPort Library 驱动（NTPortDrvSetup）并以管理员身份运行。", errCap - 1);
        FreeLibrary(dll_); dll_ = NULL;
        return false;
    }

    HMODULE nt = GetModuleHandleA("ntport.dll");
    if (!nt) nt = LoadLibraryA("ntport.dll");
    if (nt) {
        // NTPort 2.8 按序号导出：7 = Inport(port)->byte，10 = Outport(port,value)
        in_ = (Inport_t)GetProcAddress(nt, (LPCSTR)7);
        out_ = (Outport_t)GetProcAddress(nt, (LPCSTR)10);
    }
    if (!in_ || !out_) {
        if (err) wcsncpy(err, L"未找到 ntport.dll 的端口读写接口，请安装 NTPort Library 驱动。", errCap - 1);
        FreeLibrary(dll_); dll_ = NULL;
        return false;
    }
    ok_ = true;
    return true;
}

bool Ec::waitIbfClear(int timeoutMs) {
    DWORD s = GetTickCount();
    int spin = 0;
    while (in_(EC_SC) & 0x02) {
        if (++spin > 300) { Sleep(0); spin = 0; }
        if ((int)(GetTickCount() - s) > timeoutMs) return false;
    }
    return true;
}

bool Ec::waitObfSet(int timeoutMs) {
    DWORD s = GetTickCount();
    int spin = 0;
    while (!(in_(EC_SC) & 0x01)) {
        if (++spin > 4000) {
            spin = 0;
            if ((int)(GetTickCount() - s) > timeoutMs) return false;
            Sleep(0);
        }
    }
    return true;
}

int Ec::readOnce(uint8_t addr) {
    if (!waitIbfClear(40)) return -1;
    out_(EC_SC, CMD_RD);
    if (!waitIbfClear(40)) return -1;
    out_(EC_DATA, addr);
    if (!waitObfSet(60)) return -1;
    // 本机 EC 在 OBF 置位后约数十微秒才把数据写入数据寄存器，立即读会拿到上一次的旧值
    Sleep(1);
    return in_(EC_DATA) & 0xFF;
}

int Ec::readStable(uint8_t addr) {
    int prev = readOnce(addr);
    for (int i = 0; i < 8; i++) {
        int v = readOnce(addr);
        if (v >= 0 && v == prev) return v;
        prev = v;
    }
    return -1;
}

bool Ec::readByte(uint8_t addr, uint8_t* val) {
    if (!ok_) return false;
    int v = readStable(addr);
    if (v < 0) return false;
    *val = (uint8_t)v;
    return true;
}

bool Ec::writeByte(uint8_t addr, uint8_t val) {
    if (!ok_) return false;
    if (!waitIbfClear(40)) return false;
    out_(EC_SC, CMD_WR);
    if (!waitIbfClear(40)) return false;
    out_(EC_DATA, addr);
    if (!waitIbfClear(40)) return false;
    out_(EC_DATA, val);
    waitIbfClear(40);
    Sleep(1);
    return true;
}

bool Ec::vendorCmd(int cmd, int a, int b) {
    if (!ok_) return false;
    if (!waitIbfClear(40)) return false;
    out_(EC_SC, cmd);
    if (!waitIbfClear(40)) return false;
    out_(EC_DATA, a);
    if (!waitIbfClear(40)) return false;
    out_(EC_DATA, b);
    waitIbfClear(40);
    Sleep(2);
    return true;
}

bool Ec::fanInfo(int fanIndex, FanSensor* out) {
    if (!ok_ || !out) return false;
    out->valid = false;
    // 清掉可能残留的 OBF
    for (int i = 0; i < 8 && (in_(EC_SC) & 0x01); i++) (void)in_(EC_DATA);
    if (!waitIbfClear(40)) return false;
    out_(EC_SC, CMD_FAN_INFO);
    if (!waitIbfClear(40)) return false;
    out_(EC_DATA, fanIndex);
    int b[3] = { 0, 0, 0 };
    for (int k = 0; k < 3; k++) {
        if (!waitObfSet(120)) return false;   // 该固件不支持时不会有任何回应
        Sleep(1);
        b[k] = in_(EC_DATA) & 0xFF;
        Sleep(1);
    }
    out->remoteTemp = b[0];
    out->localTemp = b[1];
    out->dutyRaw = b[2];
    out->dutyPct = (b[2] * 100 + 127) / 255;
    out->valid = true;
    return true;
}

bool Ec::fanSetDuty(int fanIndex, int dutyRaw) {
    if (dutyRaw < 0) dutyRaw = 0;
    if (dutyRaw > 255) dutyRaw = 255;
    return vendorCmd(CMD_FAN_DUTY, fanIndex, dutyRaw);
}

bool Ec::fanSetAuto(int fanIndex) {
    return vendorCmd(CMD_FAN_DUTY, 0xFF, fanIndex);
}

bool Ec::fanRpm(int fanIndex, int* rpm) {
    if (!ok_ || !rpm) return false;
    *rpm = -1;
    if (fanIndex < 1 || fanIndex > 3) return false;
    uint8_t base = (uint8_t)(0xD0 + 2 * (fanIndex - 1));
    int hi = readOnce(base);
    int lo = readOnce(base + 1);
    if (hi < 0 || lo < 0) return false;
    int raw = (hi << 8) | lo;
    if (raw == 0) { *rpm = 0; return true; }
    // 计数为测速周期，转速与计数负相关；MyFanControl 作者实测拟合 RPM = 2100000 / 计数
    // （部分机型计数字节序/含义不同，读出的 RPM 会不准，故仅接受合理区间）
    int r = 2100000 / raw;
    if (r < 300 || r > 7000) return false;    // 本机固件该区域为静态表值，视为未提供
    *rpm = r;
    return true;
}

int Ec::fanCount() {
    if (!ok_) return 0;
    int v = readOnce(0xC8);
    if (v <= 0 || v > 8) return 2;
    return v;
}
