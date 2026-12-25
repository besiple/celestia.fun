// --- telemetry guard: APM/Heimdallr environment detection spoof (v0.7.6) -----
// RangersAPMDylib.framework (com.volcengine.RangersAPMDylib 5.2.14, appID 1000247,
// APMPlus SDK 2.11.1) шлёт телеметрию на https://apmplus.ap-southeast-1.volces.com:
//   /monitor/collect/c/session, .../crash, .../exception, .../performance/,
//   .../logcollect, /monitor/appmonitor/v2/settings, /apm/device_register.
// Что касается «среды» (по реверсу в IDA):
//   * заголовок каждого аплоада: is_env_abnormal = [HMDInfo isEnvAbnormal] (BOOL).
//     [HMDInfo isEnvAbnormal] -> hmd_env_regular_check (statfs по ~50 джейлбрейк-
//     путям Cydia/sshd/frida-server/unc0ver/electra... + запись /hmd_tmp_file) и
//     hmd_env_image_check (образы с именами SubstrateLoader/MobileSubstrate/
//     TweakInject/CydiaSubstrate/libsubstrate).
//   * crash-отчёт: is_env_abnormal = HMDCrashInfo.isEnvAbnormal |
//     [HMDInfo isEnvAbnormal]; у HMDCrashBinaryImage.isEnvAbnormal = путь образа
//     содержит те же 5 подстрок.
//   * hmddebug_isBeingTraced (sysctl KERN_PROC_PID, P_TRACED) — внутренний стоп
//     crash-детектора при отладчике, в отчёт напрямую не идёт.
// Форсим «чистый» ответ на ObjC-уровне (method_setImplementation, data-only;
// код __text не трогаем): телеметрия уходит как обычно, но без правды о среде.
static bool g_anti_installed = false;

static BOOL sb_anti_isEnvAbnormal(id self, SEL _cmd) { (void)self; (void)_cmd; return NO; }

static void sb_anti_install(void) {
    if (g_anti_installed) return;
    static const char *names[3] = {"HMDInfo", "HMDCrashInfo", "HMDCrashBinaryImage"};
    SEL sel = sel_registerName("isEnvAbnormal");
    int n = 0;
    for (int i = 0; i < 3; i++) {
        Class c = objc_getClass(names[i]);
        if (!c) continue;
        Method m = class_getInstanceMethod(c, sel);
        if (!m) continue;
        IMP old = method_setImplementation(m, (IMP)sb_anti_isEnvAbnormal);
        sb_logf("anti: %s.isEnvAbnormal hooked (was %p)", names[i], (void *)old);
        n++;
    }
    if (n > 0) {
        g_anti_installed = true;
        sb_logf("anti: env detection spoof ACTIVE (%d hooks)", n);
    }
}
