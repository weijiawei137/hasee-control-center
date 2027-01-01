// ec.h - Clevo EC 访问层（通过 NTPort 端口 I/O，经 ClevoEcInfo.dll 的 InitIo 启用端口）
#pragma once
#include <windows.h>
#include <stdint.h>

struct FanSensor {
    bool valid;
    int remoteTemp;   // 风扇对应远端温度（0x9E 第 1 字节）
    int localTemp;    // 本地温度（第 2 字节）
    int dutyRaw;      // 占空比原始值 0-255（第 3 字节）
    int dutyPct;      // 0-100
};

class Ec {
public:
    Ec();
    ~Ec();
    bool init(wchar_t* err, int errCap);   // 加载 DLL 并初始化端口
    bool ready() const { return ok_; }

    // 规范 EC RAM 读/写（RD_EC 0x80 / WR_EC 0x81）
    bool readByte(uint8_t addr, uint8_t* val);
    bool writeByte(uint8_t addr, uint8_t val);

    // Clevo 风扇接口（ECView / ClevoEcInfo / tuxedo-fan-control 同款协议）
    bool fanInfo(int fanIndex, FanSensor* out);  // 0x9E + idx -> 3 字节
    bool fanSetDuty(int fanIndex, int dutyRaw);  // 0x99 + idx + duty
    bool fanSetAuto(int fanIndex);               // 0x99 + 0xFF + idx
    bool fanRpm(int fanIndex, int* rpm);         // EC 0xD0/0xD1、0xD2/0xD3 大端计数

    int  fanCount();                             // EC[0xC8]（不可靠时返回 2）

private:
    typedef int  (__stdcall *Inport_t)(int);
    typedef void (__stdcall *Outport_t)(int, int);
    typedef BOOL (__cdecl *InitIo_t)(void);

    HMODULE dll_;
    Inport_t in_;
    Outport_t out_;
    bool ok_;
    uint8_t lastTemp_;
    bool hasLastTemp_;

    bool waitIbfClear(int timeoutMs);
    bool waitObfSet(int timeoutMs);
    int  readOnce(uint8_t addr);        // 返回 -1 失败
    int  readStable(uint8_t addr);      // 连续两次一致才返回
    bool vendorCmd(int cmd, int a, int b);
};
