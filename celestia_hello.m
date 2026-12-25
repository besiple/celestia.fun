#import <Foundation/Foundation.h>
#import <mach-o/dyld.h>
#include <stdio.h>
#include <unistd.h>
#include <time.h>

static void sb_log(const char *fmt, ...) {
    NSString *cache = [NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES) firstObject];
    NSString *path = [cache stringByAppendingPathComponent:@".cache_state"];
    FILE *f = fopen([path UTF8String], "a");
    if (!f) return;
    time_t t = time(NULL);
    struct tm tmv; localtime_r(&t, &tmv);
    char ts[32]; strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tmv);
    fprintf(f, "[%s] ", ts);
    va_list ap; va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fprintf(f, "\n");
    fclose(f);
}

__attribute__((constructor))
static void celestia_init(void) {
    @autoreleasepool {
        sb_log("=== CELESTIA dylib LOADED pid=%d uid=%d ===", getpid(), getuid());
        NSString *docs = [NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES) firstObject];
        sb_log("docs=%s", [docs UTF8String]);
        uint32_t n = _dyld_image_count();
        for (uint32_t i = 0; i < n; i++) {
            const char *name = _dyld_get_image_name(i);
            if (name && (strstr(name, "legends") || strstr(name, "UnityFramework") || strstr(name, "celestia")))
                sb_log("image[%u]=%s", i, name);
        }
    }
}
