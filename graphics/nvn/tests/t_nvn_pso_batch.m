// 管线归档：编即进批（pso_archive.h par_compile_kept，12-17 根修；前身 11-06 批量写回）。原先预热编完只「记下」，另一个实用档写手再编一遍装归档、序列化：
//   iPhone 一局记下两千多条只写进几百条，收局丢掉，下一局后台重编上千条。现在没命中的直接编进一批内存归档、从批里取，满一批由装满它的线程当场落盘。
//   直接包含生产 nvn_mtl.m，在真 Metal 设备上经 par_compute_ 编 70 条不同的计算管线（预热线程身份）。期望（按 PAR_BATCH=32 手算）：
//   ①a 编完当场已落盘 2 批（32 + 32）、内存里还剩 6 条，没有任何写手；① 全部落盘后批文件 3 个、batches.tsv 70 行、每行指向在的文件；
//   ② 70 个键都能经 par_archive_for 取到归档，只准命中归档地建管线（FailOnBinaryArchiveMiss）70/70 成；③ 写成计数 +70、写失败 0、装进批却取不出 0。
//   ㉓ 跨进程（本程序以子进程身份起三次，同一目录同 40 条）：第一局编完直接 SIGKILL（不收局）→ 第二局命中 32、现编 8（满批的已落盘，没满的丢）；
//   第二局正常收局 → 第三局命中 40、现编 0。反证（构建规则另编 -DPAR_BATCH=1）：①a / ① 批文件 70 个，① 不符
#include "../gfx/nvn/nvn_mtl.m"
static unsigned checks, failures;
#define REQUIRE(c) do { if (!(c)) { fprintf(stderr, "FAIL setup %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
#define VERIFY(c, ...) do { checks++; int ok_ = !!(c); if (!ok_) failures++; printf("%s ", ok_ ? "PASS" : "FAIL"); printf(__VA_ARGS__); putchar('\n'); fflush(stdout); } while (0)
// ⑯ 的假归档：照 Metal 失败分支的两种坏法——不判空就写 *error（给 nil 即崩）、交回的指针是失效的（谁 retain 谁崩），返回 NO
static void **g_fake_slot;
@interface FakeArchive : NSObject @end
@implementation FakeArchive
- (BOOL)serializeToURL:(NSURL *)url error:(void **)e { (void)url; g_fake_slot = e; *e = (void *)0x10; return NO; }
@end
// ㉓ 的子进程：同一目录、同 40 条计算管线，经正式入口（DM_PSO_USER → par_open_dir）编；打出命中 / 现编，kill = 编完自杀（不收局）、exit = 正常收局
static int child_run(const char *dir, const char *end) {
    setenv("DM_PSO_USER", [@(dir) stringByAppendingPathComponent:@"pso_user.tsv"].fileSystemRepresentation, 1);
    g_dev = MTLCreateSystemDefaultDevice(); REQUIRE(g_dev); par_open_dir(); REQUIRE(g_par_on);
    par_write_in_place = 1;
    for (int i = 0; i < 40; i++) @autoreleasepool {
        NSString *src = [NSString stringWithFormat:@"#include <metal_stdlib>\nusing namespace metal;\nkernel void k(device float *b [[buffer(0)]], uint i [[thread_position_in_grid]]) { b[i] = b[i] * %d.5 - %d.0; }", i + 3, i];
        NSError *e = nil; id<MTLLibrary> lib = [g_dev newLibraryWithSource:src options:nil error:&e]; REQUIRE(lib);
        REQUIRE(par_compute_([lib newFunctionWithName:@"k"], [NSString stringWithFormat:@"k-%02d", i], &e));
    }
    printf("CHILD hits=%llu compiled=%llu\n", (unsigned long long)atomic_load(&g_par_hits), (unsigned long long)atomic_load(&g_par_misses)); fflush(stdout);
    if (!strcmp(end, "kill")) kill(getpid(), SIGKILL);
    s2a_pso_archive_exit(); return 0;
}
// ㉙ 的子进程：gahold = 走建归档那一步的锁（par_ga_hold → par_ga_own_end），打出开始等 / 拿到的时刻（系统级单调钟，跨进程可比）；
//   gatry = 对同一把锁文件试一次不等待的 flock，打出拿不拿得到
static int child_ga(const char *mode) {
    if (!strcmp(mode, "gahold")) {
        printf("GA start %llu\n", (unsigned long long)clock_gettime_nsec_np(CLOCK_UPTIME_RAW)); fflush(stdout);
        int lk; NSSet *b = par_ga_hold(&lk); const unsigned long long t = clock_gettime_nsec_np(CLOCK_UPTIME_RAW); par_ga_own_end(nil, b, lk);
        printf("GA held %llu lock=%d\n", t, lk >= 0); fflush(stdout); return 0;
    }
    NSArray *d = par_ga_dirs(); if (!d.count) { printf("GA busy -1\n"); return 0; }
    NSString *lp = [[d[0][@"path"] stringByDeletingLastPathComponent] stringByAppendingPathComponent:@"s2a-gpuarchiver.lock"];
    int fd = open(lp.fileSystemRepresentation, O_RDWR | O_CLOEXEC); if (fd < 0) { printf("GA busy -1\n"); return 0; }
    const int got = flock(fd, LOCK_EX | LOCK_NB) == 0; if (got) flock(fd, LOCK_UN); close(fd);
    printf("GA busy %d\n", !got); fflush(stdout); return 0;
}
static int child(const char *self, const char *dir, const char *end, unsigned long long *hits, unsigned long long *comp) {
    char cmd[2048]; snprintf(cmd, sizeof cmd, "'%s' child '%s' %s", self, dir, end);
    FILE *f = popen(cmd, "r"); if (!f) return -1; char ln[512]; *hits = *comp = ~0ull;
    while (fgets(ln, sizeof ln, f)) sscanf(ln, "CHILD hits=%llu compiled=%llu", hits, comp);
    return pclose(f);
}
// ⑥b / ⑥d：一条装进新归档、按一批写（同落盘的那一步）
static void write1(NSString *k, id d) { id<MTLBinaryArchive> a = [g_dev newBinaryArchiveWithDescriptor:[MTLBinaryArchiveDescriptor new] error:nil]; REQUIRE(a && par_add_to_e(a, d, NULL)); pthread_mutex_lock(&g_par_wmu); par_write_archive(a, @[@[k, d]]); pthread_mutex_unlock(&g_par_wmu); }   // 不是池里取出的批：不经 par_batch_write（那里给取出计数减一）
// 在当前线程以预热身份经 par_compute_ 编一条（key 新、没进过归档）
static id build1(NSString *k, MTLComputePipelineDescriptor *d, int in_place) { par_write_in_place = in_place; NSError *e = nil; id ps = par_compute_(d.computeFunction, k, &e); par_write_in_place = 0; return ps; }
int main(int argc, char **argv) { @autoreleasepool {
    if (argc == 4 && !strcmp(argv[1], "child")) return child_run(argv[2], argv[3]);
    if (argc == 3 && !strcmp(argv[1], "ga")) return child_ga(argv[2]);
    g_dev = MTLCreateSystemDefaultDevice(); REQUIRE(g_dev);
    char tmpl[] = "/tmp/t_pso_batch.XXXXXX"; REQUIRE(mkdtemp(tmpl));
    g_par_dir = @(tmpl); g_par_have = [NSMutableSet set]; g_par_open = [NSMutableDictionary dictionary]; g_par_bmap = [NSMutableDictionary dictionary]; g_par_on = 1;
    enum { N = 70 }; NSMutableArray *descs = [NSMutableArray array], *keys = [NSMutableArray array];
    for (int i = 0; i < N; i++) {
        NSString *src = [NSString stringWithFormat:@"#include <metal_stdlib>\nusing namespace metal;\nkernel void k(device float *b [[buffer(0)]], uint i [[thread_position_in_grid]]) { b[i] = b[i] * %d.0 + %d.0; }", i + 2, i];
        NSError *e = nil; id<MTLLibrary> lib = [g_dev newLibraryWithSource:src options:nil error:&e]; REQUIRE(lib);
        MTLComputePipelineDescriptor *d = [MTLComputePipelineDescriptor new]; d.computeFunction = [lib newFunctionWithName:@"k"];
        [descs addObject:d]; [keys addObject:[NSString stringWithFormat:@"t-batch-%02d", i]];
    }
    uint64_t w0 = atomic_load(&g_par_written), f0 = atomic_load(&g_par_write_failed); int built = 0;
    for (int i = 0; i < N; i++) built += build1(keys[i], descs[i], 1) != nil;
    NSUInteger early = [[NSFileManager.defaultManager contentsOfDirectoryAtPath:g_par_dir error:nil] filteredArrayUsingPredicate:[NSPredicate predicateWithFormat:@"SELF BEGINSWITH 'batch-' AND SELF ENDSWITH '.metalarchive'"]].count;
    long mem = par_left();
    VERIFY(built == N && early == 2 && mem == 6, "①a 编 %d/%d 条；编完当场批文件 %lu 个（期望 2）、内存里 %ld 条（期望 6）", built, N, (unsigned long)early, mem);
    par_seal_all(0);
    NSArray *names = [NSFileManager.defaultManager contentsOfDirectoryAtPath:g_par_dir error:nil];
    NSUInteger files = [names filteredArrayUsingPredicate:[NSPredicate predicateWithFormat:@"SELF BEGINSWITH 'batch-' AND SELF ENDSWITH '.metalarchive'"]].count;
    NSString *idx = [NSString stringWithContentsOfFile:[g_par_dir stringByAppendingPathComponent:@"batches.tsv"] encoding:NSUTF8StringEncoding error:nil];
    NSUInteger lines = 0, dangling = 0;
    for (NSString *ln in [idx componentsSeparatedByString:@"\n"]) { NSArray *c = [ln componentsSeparatedByString:@"\t"]; if (c.count != 2) continue; lines++;
        if (![NSFileManager.defaultManager fileExistsAtPath:[g_par_dir stringByAppendingPathComponent:c[1]]]) dangling++; }
    VERIFY(files == 3 && lines == N && dangling == 0, "① 批文件 %lu 个（期望 3）、索引 %lu 行（期望 70）、指向不存在文件 %lu 行（期望 0）", (unsigned long)files, (unsigned long)lines, (unsigned long)dangling);
    int got = 0;
    for (int i = 0; i < N; i++) { id<MTLBinaryArchive> a = par_archive_for(keys[i]); if (!a) continue;
        MTLComputePipelineDescriptor *d = [descs[i] copy]; d.binaryArchives = @[a]; NSError *e = nil;
        if ([g_dev newComputePipelineStateWithDescriptor:d options:MTLPipelineOptionFailOnBinaryArchiveMiss reflection:nil error:&e]) got++; }
    VERIFY(got == N, "② 只准命中归档地建管线 %d/%d", got, N);
    VERIFY(atomic_load(&g_par_written) - w0 == N && atomic_load(&g_par_write_failed) == f0 && !atomic_load(&g_par_kept_miss), "③ 写成 +%llu（期望 70）、写失败 +%llu（期望 0）、装进批却取不出 %llu（期望 0）",
           (unsigned long long)(atomic_load(&g_par_written) - w0), (unsigned long long)(atomic_load(&g_par_write_failed) - f0), (unsigned long long)atomic_load(&g_par_kept_miss));
    {   // ③b Metal 不收进归档的管线不算写盘失败（12-05：iPhone 上片元写深度、没有深度附件的管线归档拒收，原先报成红行「写不进这一批」）：
        //   片元写深度、颜色 R32Float、没有深度附件的渲染管线，以预热身份经 par_render_ 编。期望：写失败 +0；建得出时不进归档 + 装进批 = 1（Metal 收不收由本机定，两条路都打出来）
        NSString *src = @"#include <metal_stdlib>\nusing namespace metal;\nstruct V { float4 p [[position]]; };\nstruct F { float c [[color(0)]]; float d [[depth(any)]]; };\n"
                        "vertex V vs(uint i [[vertex_id]]) { V o; o.p = float4(float(i & 1), float(i >> 1), 0, 1); return o; }\n"
                        "fragment F fs(V in [[stage_in]]) { F o; o.c = in.p.x; o.d = 0.5; return o; }";
        NSError *e = nil; id<MTLLibrary> lib = [g_dev newLibraryWithSource:src options:nil error:&e]; REQUIRE(lib);
        MTLRenderPipelineDescriptor *rd = [MTLRenderPipelineDescriptor new]; rd.vertexFunction = [lib newFunctionWithName:@"vs"]; rd.fragmentFunction = [lib newFunctionWithName:@"fs"];
        rd.colorAttachments[0].pixelFormat = MTLPixelFormatR32Float;   // 深度附件不设（Invalid）
        uint64_t wf = atomic_load(&g_par_write_failed), rf = atomic_load(&g_par_refused), rc0 = atomic_load(&g_par_ref_cls[0]), rc3 = atomic_load(&g_par_ref_cls[3]); long ww = par_left();
        par_write_in_place = 1; id rps = par_render_(rd, @"t-depth-noatt", &e); par_write_in_place = 0;
        uint64_t dwf = atomic_load(&g_par_write_failed) - wf, drf = atomic_load(&g_par_refused) - rf, dww = (uint64_t)(par_left() - ww);
        par_seal_all(0);
        //   本机运行时都建不出（有的 macOS 版本按非法管线拒）：那是建管线失败、不是归档拒收——交回 nil 与 Metal 的错误，不计拒收、不进批
        VERIFY(dwf == 0 && (rps ? drf + dww == 1 : drf + dww == 0 && e != nil), "③b 片元写深度、没有深度附件（运行时建得出：%s）：写失败 +%llu（期望 0）、不进归档 +%llu、装进批 +%llu（建得出时合计期望 1，建不出时 0 且带错误：%s）",
               rps ? "是" : "否", (unsigned long long)dwf, (unsigned long long)drf, (unsigned long long)dww, e ? "有" : "无");
        //   ③c 拒收分桶：被拒的这条记进「渲染」桶、不进「带深度附件」桶（它没有深度附件）；没被拒两桶都不动
        uint64_t d0 = atomic_load(&g_par_ref_cls[0]) - rc0, d3 = atomic_load(&g_par_ref_cls[3]) - rc3;
        VERIFY(d0 == drf && d3 == 0, "③c 拒收分桶：渲染 +%llu（期望等于拒收 +%llu）、带深度附件 +%llu（期望 0）", (unsigned long long)d0, (unsigned long long)drf, (unsigned long long)d3);
    }
    // 11-23：写归档不再留 .writing；「不再写」只认版本先验与崩溃处理器的真崩记录（⑬ ⑭）。老版本留下的标记（被划掉 / 内存超限 / 挂起被杀都会留）起局删掉、照常写
    NSString *wflag = [g_par_dir stringByAppendingPathComponent:PAR_WRITING];
    char t3[] = "/tmp/t_pso_dead3.XXXXXX"; REQUIRE(mkdtemp(t3));   // 老版本的全机标记放临时目录（par_dead_cleanup 按目录删，不碰本机真实的 Application Support）
    VERIFY(![NSFileManager.defaultManager fileExistsAtPath:wflag], "④ 写完 70 条：归档目录里没有 .writing 标记（新版不留）");
    // ⑤ 反证（原判据）：老版本写到一半被杀留下的标记（带版本行，原先据此从此不写）→ 起局删掉、照常写
    REQUIRE(([@"s2a-pso-writing 2 pid=1 batch-x\n" writeToFile:wflag atomically:NO encoding:NSUTF8StringEncoding error:nil]));
    par_check_dead_write();
    VERIFY(g_par_nowrite == 0 && ![NSFileManager.defaultManager fileExistsAtPath:wflag], "⑤ 老版本被杀留下的 .writing（没有真崩记录）：标记删掉、照常写（nowrite=%d，应 0）", g_par_nowrite);
    REQUIRE([@"batch-x" writeToFile:wflag atomically:NO encoding:NSUTF8StringEncoding error:nil]);   // 更老的无版本行标记
    par_check_dead_write();
    VERIFY(g_par_nowrite == 0 && ![NSFileManager.defaultManager fileExistsAtPath:wflag], "⑦ 更老的无版本行标记：同样删掉、照常写（nowrite=%d）", g_par_nowrite);
    // ⑥ #756 根修（11-23）：全机「写归档时真崩」标记不再停写——老版本留下的标记起局删掉、照常写；序列化失败不读 Metal 交回的 error（那个指针是坏的），只计数、这一批不写
    { char sd[1100]; snprintf(sd, sizeof sd, "%s/S2Arm", t3); mkdir(sd, 0755); snprintf(sd, sizeof sd, "%s/S2Arm/pso_archive_dead.txt", t3);
      REQUIRE(([@"Version 26.0 (Build 23A330)\n" writeToFile:@(sd) atomically:NO encoding:NSUTF8StringEncoding error:nil]));
      int del = par_dead_cleanup(@(t3)); par_check_dead_write();
      VERIFY(del == 1 && access(sd, F_OK) != 0 && g_par_nowrite == 0, "⑥a 老版本的全机真崩标记：起局删掉（删了 %d、还在 %d）、照常写（nowrite=%d，应 0）", del, access(sd, F_OK) == 0, g_par_nowrite); }
    { NSString *saved = g_par_dir; g_par_dir = [NSString stringWithFormat:@"%s/no-such-dir/pipelines", t3];   // 写不进的目录：序列化必失败
      uint64_t sf0 = atomic_load(&g_par_ser_failed), w2 = atomic_load(&g_par_written);
      write1(@"t-ser-fail", descs[3]);
      pthread_mutex_lock(&g_par_mu); BOOL had = [g_par_have containsObject:@"t-ser-fail"]; pthread_mutex_unlock(&g_par_mu);
      g_par_dir = saved;
      VERIFY(atomic_load(&g_par_ser_failed) == sf0 + 1 && atomic_load(&g_par_written) == w2 && !had,
             "⑥b 序列化失败（目录写不进）：不崩、没写成计数 +%llu（应 1）、写成 +%llu（应 0）、键没记成已写（%d，应 0）",
             (unsigned long long)(atomic_load(&g_par_ser_failed) - sf0), (unsigned long long)(atomic_load(&g_par_written) - w2), had); }
    // ⑥d 序列化失败不动已有归档（11-30 D-SKTJ）：归档目录只读时写一批 → 失败；已写的批文件与索引逐字节不变、没有残留 .tmp；目录恢复可写后同一批照写成、按键取得回
    { NSMutableDictionary *was = [NSMutableDictionary dictionary]; NSFileManager *fm = NSFileManager.defaultManager;
      for (NSString *n in [fm contentsOfDirectoryAtPath:g_par_dir error:nil]) was[n] = [NSData dataWithContentsOfFile:[g_par_dir stringByAppendingPathComponent:n]];
      uint64_t sf0 = atomic_load(&g_par_ser_failed), w3 = atomic_load(&g_par_written); REQUIRE(!chmod(g_par_dir.fileSystemRepresentation, 0555));
      write1(@"t-ser-ro", descs[4]);
      REQUIRE(!chmod(g_par_dir.fileSystemRepresentation, 0755));
      NSArray *now = [fm contentsOfDirectoryAtPath:g_par_dir error:nil]; int same = now.count == was.count;
      for (NSString *n in now) same &= [was[n] isEqualToData:[NSData dataWithContentsOfFile:[g_par_dir stringByAppendingPathComponent:n]]];
      VERIFY(was.count == 4 && same && atomic_load(&g_par_ser_failed) == sf0 + 1 && atomic_load(&g_par_written) == w3,
             "⑥d 序列化失败：已有 %lu 个文件（应 4：3 批 + 索引）逐字节不变 %d（应 1）、失败计数 +%llu（应 1）、写成 +%llu（应 0）", (unsigned long)was.count, same,
             (unsigned long long)(atomic_load(&g_par_ser_failed) - sf0), (unsigned long long)(atomic_load(&g_par_written) - w3));
      write1(@"t-ser-ro", descs[4]);
      VERIFY(atomic_load(&g_par_written) == w3 + 1 && par_archive_for(@"t-ser-ro"), "⑥d 下次照写：写成 +%llu（应 1）、按键取得回", (unsigned long long)(atomic_load(&g_par_written) - w3)); }
    g_par_nowrite = 1;   // 版本先验命中时（⑬）：照旧直接编，不进批
    long before = par_left(); id nps = build1(@"t-after-dead-write", descs[0], 1); long after = par_left();
    VERIFY(nps && after == before, "⑥c 不写时照编（%d）、不进批（内存 %ld → %ld）", nps != nil, before, after);
    g_par_nowrite = 0; atomic_store(&g_par_closing, 0);
    // ⑳ 补编（par_write_in_place = 2）与预热（= 1）在两个线程上交错编，各装各的批、谁也不排在谁后面；限时写盘给足时间 → 内存剩 0、5 条都进归档
    { NSArray *in = @[@"t-w0", @"t-f0", @"t-w1", @"t-f1", @"t-w2"]; dispatch_group_t g = dispatch_group_create();
      for (NSUInteger i = 0; i < in.count; i++) { NSString *k = in[i]; MTLComputePipelineDescriptor *d = descs[10 + i]; int ip = [k hasPrefix:@"t-f"] ? 2 : 1;
          dispatch_group_async(g, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ build1(k, d, ip); }); }
      dispatch_group_wait(g, DISPATCH_TIME_FOREVER);
      long mem = par_left(), left = par_flush_for(60000, "unit test"); int in5 = 0; for (NSString *k in in) in5 += [g_par_have containsObject:k];
      VERIFY(mem == 5 && left == 0 && in5 == 5, "⑳ 两种身份各编：内存里 %ld 条（期望 5）；限时写盘时间够：剩 %ld（期望 0）、进归档 %d（期望 5）", mem, left, in5); }
    // ㉑ 写盘卡住（占住写锁）→ 到点就返回，不陪它等：上限 200 ms，期望 ≥ 200 ms 回来（下沿证等满上限）、这一条没进归档；放开后它照常写完。
    //   「不陪它等」按事件判、不量墙钟上沿（12-17 墙钟上限普查：原判 < 1500 ms）：写锁由本测持到 par_flush_for 返回之后，陪着等的实现回不来（外层超时红）
    { REQUIRE(build1(@"t-stuck", descs[15], 1));
      pthread_mutex_lock(&g_par_wmu); uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW); par_flush_for(200, "unit test, stuck"); double ms = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0) / 1e6;
      pthread_mutex_lock(&g_par_mu); int had = [g_par_have containsObject:@"t-stuck"]; pthread_mutex_unlock(&g_par_mu); pthread_mutex_unlock(&g_par_wmu);
      int fin = 0; for (int i = 0; i < 1000 && !fin; i++) { usleep(10000); pthread_mutex_lock(&g_par_mu); fin = [g_par_have containsObject:@"t-stuck"]; pthread_mutex_unlock(&g_par_mu); }
      VERIFY(ms >= 190 && !had && fin, "㉑ 写盘卡住、写锁仍被占着时 %.0f ms 后返回（期望 ≥ 200）、当时没进归档 %d（期望 1）、放开后写完 %d（期望 1）", ms, !had, fin); }
    // ㉒ 限时落盘：剩的时间写不完这一批 → 不起（不起写到一半的批）；每条 1000 s、剩 10 s → 一批都不写；每条按 0（没量过）→ 写
    { REQUIRE(build1(@"t-fit0", descs[20], 1) && build1(@"t-fit1", descs[21], 1)); uint64_t w = atomic_load(&g_par_written);
      atomic_store(&g_par_item_ns, 1000000000000ull); par_seal_all(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + 10000000000ull); long kept = par_left(); uint64_t w1 = atomic_load(&g_par_written) - w;
      atomic_store(&g_par_item_ns, 0); par_seal_all(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + 10000000000ull);
      VERIFY(kept == 2 && w1 == 0 && par_left() == 0 && atomic_load(&g_par_written) - w == 2, "㉒ 写不完：留 %ld 条（期望 2）、写 %llu（期望 0）；量过前：留 %ld、写 %llu（期望 0、2）",
             kept, (unsigned long long)w1, par_left(), (unsigned long long)(atomic_load(&g_par_written) - w)); }
    // ㉔ 定时落盘（PAR_SEAL_MS 的兜底）只认「还是那一批」：代号对不上不动，对得上就落盘
    { REQUIRE(build1(@"t-timer", descs[22], 1)); ParBatch *b = NULL; uint64_t gen = 0;
      for (int i = 0; i < PAR_POOL; i++) { pthread_mutex_lock(&g_par_pool[i].mu); if (g_par_pool[i].items.count) { b = &g_par_pool[i]; gen = b->gen; } pthread_mutex_unlock(&g_par_pool[i].mu); }
      REQUIRE(b); par_batch_seal_gen(b, gen + 1); long stale = par_left(); par_batch_seal_gen(b, gen);
      VERIFY(stale == 1 && par_left() == 0 && [g_par_have containsObject:@"t-timer"], "㉔ 代号不对：内存留 %ld（期望 1）；代号对：留 %ld（期望 0）、进归档", stale, par_left()); }
    // ㉕ 同键在批里还没落盘时再来（12-17 iPhone 实机：键只在落盘后查得到，一局计写 6056 条、下一局只剩 4169 个不同键）：第二次从那一批取——
    //   现编只 +1、命中 +1、内存批不再多装、落盘只写一份。改前：现编 +2、内存批多装一条、写成 +2
    { uint64_t m0 = atomic_load(&g_par_misses), h0 = atomic_load(&g_par_hits), w0x = atomic_load(&g_par_written);
      REQUIRE(par_left() == 0);
      id p1 = build1(@"t-again", descs[23], 1); long mem1 = par_left();
      id p2 = build1(@"t-again", descs[23], 1); long mem2 = par_left();
      par_seal_all(0);
      uint64_t dm = atomic_load(&g_par_misses) - m0, dh = atomic_load(&g_par_hits) - h0, dw = atomic_load(&g_par_written) - w0x;
      VERIFY(p1 && p2 && mem1 == 1 && mem2 == 1 && dm == 1 && dh == 1 && dw == 1,
             "㉕ 同键落盘前再来：现编 +%llu、命中 +%llu（期望 1、1）；内存批 %ld → %ld（期望 1 → 1）；落盘写成 +%llu（期望 1）",
             (unsigned long long)dm, (unsigned long long)dh, mem1, mem2, (unsigned long long)dw); }
    // ㉖ 写一批不能删掉别的活着的批的 Metal 工作目录（12-17 iPhone 实机：一局拒收 3732 条全是「cannot open …/gpuarchiver-xxxx/PersistentState」）。
    //   Metal 在一份归档第一次加管线时建它的 gpuarchiver-* 目录（Mac 实测），原先写一批时把「写前、写后两次列目录之间新出现的」全删：写的同时别的线程
    //   新建的批（第一次加管线）的目录也在其中，那一批之后再加就报这句。这里按那个交错走：A 一批装着 → 写的那一方取写前快照 → B 新建一批、第一次加 →
    //   写的那一方删「新出现的」→ B 的目录还在、再往 B 加成功；随后真落 A → A 名下的目录删掉（不留垃圾）。改前：B 的目录被删、再往 B 加失败
    { REQUIRE(par_left() == 0);
      const int tlk = par_ga_lock();   // 写的那一方的列目录窗口在跨进程锁里（同生产写盘）：门禁机并发跑的别的进程此时不建、不删目录（本进程的线程不受这把锁挡）
      // 本局没编过的管线（编过的再加进归档 Metal 不建工作目录）：常数带进程号，跨局也不同
      NSMutableArray<MTLComputePipelineDescriptor *> *fresh = [NSMutableArray array];
      for (int i = 0; i < 3; i++) { NSString *src = [NSString stringWithFormat:@"#include <metal_stdlib>\nusing namespace metal;\nkernel void g(device float *b [[buffer(0)]], uint i [[thread_position_in_grid]]) { b[i] = b[i] * %d.0 - %d.0; }", 7000 + i, (int)getpid()];
          id<MTLLibrary> lib = [g_dev newLibraryWithSource:src options:nil error:nil]; REQUIRE(lib); MTLComputePipelineDescriptor *d = [MTLComputePipelineDescriptor new]; d.computeFunction = [lib newFunctionWithName:@"g"]; [fresh addObject:d]; }
      for (int i = 0; i < PAR_POOL; i++) { pthread_mutex_lock(&g_par_pool[i].mu); g_par_pool[i].a = nil; g_par_pool[i].ga_ok = 0; pthread_mutex_unlock(&g_par_pool[i].mu); }   // 都从新建的批起
      NSSet<NSString *> *g0 = par_ga_snap();
      REQUIRE(build1(@"t-gaA", fresh[0], 1));
      ParBatch *ba = NULL; for (int i = 0; i < PAR_POOL; i++) { pthread_mutex_lock(&g_par_pool[i].mu); if (g_par_pool[i].items.count) ba = &g_par_pool[i]; pthread_mutex_unlock(&g_par_pool[i].mu); }
      REQUIRE(ba); NSMutableSet *fa = [par_ga_snap() mutableCopy]; [fa minusSet:g0];
      NSSet<NSString *> *wbefore = par_ga_snap();   // 写的那一方：写前快照
      pthread_mutex_lock(&ba->mu);                   // 持住 A，逼 B 用另一批
      __block id pb = nil; MTLComputePipelineDescriptor *db = fresh[1];
      dispatch_sync(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ pb = build1(@"t-gaB", db, 1); });
      pthread_mutex_unlock(&ba->mu); REQUIRE(pb);
      ParBatch *bb = NULL; for (int i = 0; i < PAR_POOL; i++) if (&g_par_pool[i] != ba) { pthread_mutex_lock(&g_par_pool[i].mu); if (g_par_pool[i].items.count) bb = &g_par_pool[i]; pthread_mutex_unlock(&g_par_pool[i].mu); }
      REQUIRE(bb); NSMutableSet *fb = [par_ga_snap() mutableCopy]; [fb minusSet:wbefore];
      pthread_mutex_lock(&g_par_wmu); par_ga_remove_new(wbefore, nil); pthread_mutex_unlock(&g_par_wmu);   // 写的那一方删「新出现的」
      int b_dir = 0; for (NSString *f in fb) b_dir += [NSFileManager.defaultManager fileExistsAtPath:f];
      pthread_mutex_lock(&bb->mu); BOOL add = bb->a && par_add_to_e(bb->a, fresh[2], NULL); pthread_mutex_unlock(&bb->mu);
      pthread_mutex_lock(&ba->mu); uint64_t ga = ba->gen; pthread_mutex_unlock(&ba->mu);
      par_batch_seal_gen(ba, ga);
      int a_dir = 0; for (NSString *f in fa) a_dir += [NSFileManager.defaultManager fileExistsAtPath:f];
      par_ga_unlock(tlk);
      VERIFY(fa.count == 1 && fb.count == 1 && b_dir == 1 && add && a_dir == 0 && [g_par_have containsObject:@"t-gaA"],
             "㉖ 写的同时新建一批：A 新目录 %lu、B 新目录 %lu（期望 1、1）；删「新出现的」后 B 的还在 %d（期望 1）、再往 B 加 %s（期望成）；落 A 后 A 的删了（剩 %d，期望 0）",
             (unsigned long)fa.count, (unsigned long)fb.count, b_dir, add ? "成" : "败", a_dir);
      par_seal_all(0); REQUIRE(par_left() == 0); }
    // ㉗ 一批的第一条被 Metal 拒（不建工作目录），下一条才加成、这时才建目录（12-18 iPhone 实机第三轮：一批 53 条全拒在同一个 gpuarchiver-6d30ee）：
    //   这个目录也要记到这一批名下，同时写盘的那一方删「新出现的」时不能删它。按那个状态走：这一批有归档、没登记过目录（= 第一条被拒后的样子）→
    //   写的那一方取写前快照 → 往这一批编一条（加成、建目录）→ 写的那一方删「新出现的」→ 目录还在、再往这一批加成功。改前：只在新建时登记，目录被删、再加失败
    { REQUIRE(par_left() == 0); par_pool_init();
      const int tlk = par_ga_lock();   // 写的那一方的列目录窗口在跨进程锁里（同生产写盘）：门禁机并发跑的别的进程此时不建、不删目录（本进程的线程不受这把锁挡）
      NSMutableArray<MTLComputePipelineDescriptor *> *fresh = [NSMutableArray array];   // 本局没编过的（同 ㉖）
      for (int i = 0; i < 2; i++) { NSString *src = [NSString stringWithFormat:@"#include <metal_stdlib>\nusing namespace metal;\nkernel void g(device float *b [[buffer(0)]], uint i [[thread_position_in_grid]]) { b[i] = b[i] * %d.0 - %d.0; }", 8000 + i, (int)getpid()];
          id<MTLLibrary> lib = [g_dev newLibraryWithSource:src options:nil error:nil]; REQUIRE(lib); MTLComputePipelineDescriptor *d = [MTLComputePipelineDescriptor new]; d.computeFunction = [lib newFunctionWithName:@"g"]; [fresh addObject:d]; }
      ParBatch *bc = &g_par_pool[0];
      for (int i = 1; i < PAR_POOL; i++) pthread_mutex_lock(&g_par_pool[i].mu);   // 只留第 0 批可用，逼这一条进它
      pthread_mutex_lock(&bc->mu); bc->a = [g_dev newBinaryArchiveWithDescriptor:[MTLBinaryArchiveDescriptor new] error:nil]; bc->ga_ok = 0; pthread_mutex_unlock(&bc->mu);
      REQUIRE(bc->a);
      NSSet<NSString *> *wbefore = par_ga_snap();
      __block id pc = nil; MTLComputePipelineDescriptor *dc = fresh[0];
      dispatch_sync(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ pc = build1(@"t-gaC", dc, 1); });
      for (int i = 1; i < PAR_POOL; i++) pthread_mutex_unlock(&g_par_pool[i].mu);
      REQUIRE(pc);
      NSMutableSet *fc = [par_ga_snap() mutableCopy]; [fc minusSet:wbefore];
      pthread_mutex_lock(&g_par_wmu); par_ga_remove_new(wbefore, nil); pthread_mutex_unlock(&g_par_wmu);
      int c_dir = 0; for (NSString *f in fc) c_dir += [NSFileManager.defaultManager fileExistsAtPath:f];
      pthread_mutex_lock(&bc->mu); NSUInteger ci = bc->items.count; BOOL add = bc->a && par_add_to_e(bc->a, fresh[1], NULL); pthread_mutex_unlock(&bc->mu);
      par_ga_unlock(tlk);
      VERIFY(ci == 1 && fc.count == 1 && c_dir == 1 && add,
             "㉗ 第一条被拒后的批、下一条加成才建目录：进了这一批 %lu 条（期望 1）、新目录 %lu（期望 1）；删「新出现的」后还在 %d（期望 1）、再往这批加 %s（期望成）",
             (unsigned long)ci, (unsigned long)fc.count, c_dir, add ? "成" : "败");
      par_seal_all(0); REQUIRE(par_left() == 0); }
    // ㉘ 同键来时它那一批已被取走、正在写（12-18 iPhone 实机第四轮：冷局 228 次，原先照旧整条再编）：给编进批时建出的同一个管线对象，
    //   不等写完、不再编。按那个时序走：编一条进批 → 取走这一批（代号变了、还没写）→ 同键再来 → 再写那一批。
    //   期望现编只 +1、复用 +1、「晚了」+0、拿到的是同一个对象；写完后这个键的对象不再留着。改前：现编 +2、晚了 +1、是另一个对象
    { REQUIRE(par_left() == 0);
      uint64_t m0 = atomic_load(&g_par_misses), r0 = atomic_load(&g_par_kept_reuse), l0 = atomic_load(&g_par_kept_late);
      id p1 = build1(@"t-late", descs[27], 1);
      ParBatch *b = NULL; for (int i = 0; i < PAR_POOL; i++) { pthread_mutex_lock(&g_par_pool[i].mu); if (g_par_pool[i].items.count) b = &g_par_pool[i]; pthread_mutex_unlock(&g_par_pool[i].mu); }
      REQUIRE(p1 && b);
      pthread_mutex_lock(&b->mu); id<MTLBinaryArchive> a = nil; NSArray *items = par_batch_take(b, &a); pthread_mutex_unlock(&b->mu);   // 取走、还没写
      id p2 = build1(@"t-late", descs[27], 1);
      uint64_t dm = atomic_load(&g_par_misses) - m0, dr = atomic_load(&g_par_kept_reuse) - r0, dl = atomic_load(&g_par_kept_late) - l0;
      par_batch_write(a, items, 1);
      pthread_mutex_lock(&g_par_mu); BOOL held = g_par_kept_ps[@"t-late"] != nil; pthread_mutex_unlock(&g_par_mu);
      VERIFY(p2 == p1 && dm == 1 && dr == 1 && dl == 0 && !held && [g_par_have containsObject:@"t-late"],
             "㉘ 批在写时同键再来：同一个对象 %s（期望是）；现编 +%llu、复用 +%llu、晚了 +%llu（期望 1、1、0）；写完后对象还留着 %s（期望否）",
             p2 == p1 ? "是" : "否", (unsigned long long)dm, (unsigned long long)dr, (unsigned long long)dl, held ? "是" : "否");
      par_seal_all(0); REQUIRE(par_left() == 0); }
    // ㉚ 全部落盘要等别的线程已取走、还在写的批（12-23 门禁定因：补随包时定时落盘在负载高时先取走一批、慢慢写，补编线程的 par_seal_all 见池空就返回，
    //   「补完」时键还不在归档里）。按那个时序走：另一线程占住写锁 300 ms → 定时落盘那一步取走这一批、等写锁 → 本线程 par_seal_all(0) → 返回时键已在归档。
    //   判的是返回时的状态、不量墙钟；改前：池空即返回，键不在（写锁 300 ms 后才放）
    { REQUIRE(par_left() == 0);
      REQUIRE(build1(@"t-flight", descs[28], 1));
      ParBatch *b = NULL; uint64_t gen = 0;
      for (int i = 0; i < PAR_POOL; i++) { pthread_mutex_lock(&g_par_pool[i].mu); if (g_par_pool[i].items.count) { b = &g_par_pool[i]; gen = b->gen; } pthread_mutex_unlock(&g_par_pool[i].mu); }
      REQUIRE(b);
      dispatch_semaphore_t locked = dispatch_semaphore_create(0); dispatch_group_t g = dispatch_group_create();
      dispatch_group_async(g, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ pthread_mutex_lock(&g_par_wmu); dispatch_semaphore_signal(locked); usleep(300000); pthread_mutex_unlock(&g_par_wmu); });
      dispatch_semaphore_wait(locked, DISPATCH_TIME_FOREVER);
      dispatch_group_async(g, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ par_batch_seal_gen(b, gen); });
      while (par_left()) usleep(1000);   // 定时落盘那一步已取走（取走时内存条数减掉），在等写锁
      par_seal_all(0);
      pthread_mutex_lock(&g_par_mu); int have = [g_par_have containsObject:@"t-flight"]; pthread_mutex_unlock(&g_par_mu);
      dispatch_group_wait(g, DISPATCH_TIME_FOREVER);
      VERIFY(have, "㉚ 别的线程取走、还在写的批：par_seal_all(0) 返回时键在归档 %d（期望 1）", have); }
    // ㉙ 建归档也在跨进程锁里（12-18 门禁 Mac 定因：编即进批把建归档挪到编译线程，只拿了进程内锁；别的进程写批的列目录窗口里本进程建的目录被删，
    //   序列化失败、⑳ 少一条、㉓b 满批没落盘；两个进程并发跑本单测 10 局 9 局红）。
    //   a：本进程持锁（同写批的那一方）→ 子进程走建归档的那一步，必须等到这边放锁才拿到。改前：子进程不等，拿到的时刻早于放锁。
    //   b：同进程两个线程各拿一次、其中一个放掉后，别的进程仍拿不到（进程内计数；改前 flock 锁的是打开的文件，先放的那个把整个进程的锁放掉）。
    //   门禁机上别的进程可能同时持这把锁：两条都只会因此「假绿」（等得更久 / 本来就拿不到），不会假红；不判「放锁后别人拿得到」
    { const int lk0 = par_ga_lock();
      if (lk0 < 0) { par_ga_unlock(lk0); printf("SKIP ㉙ 打不开跨进程锁文件（不判）\n"); }
      else {
        char cmd[2048]; snprintf(cmd, sizeof cmd, "'%s' ga gahold", argv[0]);
        FILE *f = popen(cmd, "r"); REQUIRE(f); char ln[256]; unsigned long long ts = 0, th = 0; int lock_ok = 0;
        REQUIRE(fgets(ln, sizeof ln, f) && sscanf(ln, "GA start %llu", &ts) == 1);   // 子进程已到建归档那一步之前
        usleep(300 * 1000);                                                          // 给它足够时间撞上锁
        const unsigned long long trel = clock_gettime_nsec_np(CLOCK_UPTIME_RAW); par_ga_unlock(lk0);
        while (fgets(ln, sizeof ln, f)) sscanf(ln, "GA held %llu lock=%d", &th, &lock_ok);
        const int rc = pclose(f);
        VERIFY(rc == 0 && lock_ok && th >= trel, "㉙a 别的进程建归档等这边放锁：子进程拿到锁在放锁之后 %s（拿到 %+.1f ms，相对放锁；子进程拿锁 %d、退出 %d）",
               th >= trel ? "是" : "否", ((double)th - (double)trel) / 1e6, lock_ok, rc);
        const int l1 = par_ga_lock();
        dispatch_sync(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ const int l2 = par_ga_lock(); par_ga_unlock(l2); });   // 另一个线程拿了又放
        snprintf(cmd, sizeof cmd, "'%s' ga gatry", argv[0]); f = popen(cmd, "r"); REQUIRE(f); int busy = -2;
        while (fgets(ln, sizeof ln, f)) sscanf(ln, "GA busy %d", &busy);
        pclose(f); par_ga_unlock(l1);
        VERIFY(busy == 1, "㉙b 同进程另一个线程放锁后，别的进程仍拿不到：%s（busy=%d，期望 1）", busy == 1 ? "是" : "否", busy);
      } }
    // ⑧ 正常收局（#618 / 12-14）：内存里的 2 条先落盘再走（时间给足）、不留标记，下一局照常写
    REQUIRE(build1(@"t-exit0", descs[16], 1) && build1(@"t-exit1", descs[17], 1));
    g_par_exit_ms = 60000;
    s2a_pso_archive_exit();
    VERIFY([g_par_have containsObject:@"t-exit0"] && [g_par_have containsObject:@"t-exit1"], "⑧0 收局前把内存批落盘：2 条都进归档");
    VERIFY(![NSFileManager.defaultManager fileExistsAtPath:wflag], "⑧ 写到一半正常收局：没有标记");
    par_check_dead_write();
    VERIFY(g_par_nowrite == 0, "⑨ 下一局起局：照常写（nowrite=%d）", g_par_nowrite);
    // 收局之后再落一批（与收局赛跑输了的那一侧）：不写
    uint64_t w1 = atomic_load(&g_par_written);
    write1(@"t-after-exit", descs[1]);
    VERIFY(![NSFileManager.defaultManager fileExistsAtPath:wflag] && atomic_load(&g_par_written) == w1, "⑩ 收局后起的一批：不留标记、不写（写成 +%llu）", (unsigned long long)(atomic_load(&g_par_written) - w1));
    before = par_left(); id xps = build1(@"t-after-exit-note", descs[2], 1); after = par_left();
    VERIFY(xps && after == before, "⑪ 收局后照编（%d）、不进批（内存 %ld → %ld）", xps != nil, before, after);
    // ㉓ 中途被杀不丢满批、正常收局全留（跨进程，同一目录三局）
    { char cd[] = "/tmp/t_pso_kill.XXXXXX"; REQUIRE(mkdtemp(cd)); unsigned long long h1, c1, h2, c2, h3, c3;
      int r1 = child(argv[0], cd, "kill", &h1, &c1), r2 = child(argv[0], cd, "exit", &h2, &c2), r3 = child(argv[0], cd, "exit", &h3, &c3);
      VERIFY(h1 == 0 && c1 == 40 && r1 != 0, "㉓a 第一局：命中 %llu、现编 %llu（期望 0、40），编完被杀（退出 %d，期望非 0）", h1, c1, r1);
      VERIFY(h2 == 32 && c2 == 8 && r2 == 0, "㉓b 第二局（上一局被杀）：命中 %llu、现编 %llu（期望 32、8：满批已落盘，没满的 8 条丢）", h2, c2);
      VERIFY(h3 == 40 && c3 == 0 && r3 == 0, "㉓c 第三局（上一局正常收局）：命中 %llu、现编 %llu（期望 40、0）", h3, c3);
      [NSFileManager.defaultManager removeItemAtPath:@(cd) error:nil]; }
    { char cmd[256]; snprintf(cmd, sizeof cmd, "rm -rf '%s'", t3); system(cmd); }
    [NSFileManager.defaultManager removeItemAtPath:g_par_dir error:nil];
    // ⑬ #756 版本先验（期望按玩家诊断定的区间手写）：iOS 18.0–18.3 不写；18.4、17.7、26.0 与非 iOS 的 18.2 照写
    VERIFY(par_os_gate(1, 18, 0) && par_os_gate(1, 18, 3) && !par_os_gate(1, 18, 4) && !par_os_gate(1, 17, 7) && !par_os_gate(1, 26, 0) && !par_os_gate(0, 18, 2),
           "⑬ 版本先验：iOS 18.0 / 18.3 不写，18.4 / 17.7 / 26.0 / 非 iOS 18.2 照写");
    // ⑬b macOS 同代（D-K7DM 15.2、D-TWC9 15.3.1、D-694R 15.3 每局崩在 airntSerializeToURL）：15.0 / 15.2 / 15.3 不写；15.4、15.6、14.7、26.0、27.3 照写；iOS 15.2 照写
    VERIFY(par_os_gate(0, 15, 0) && par_os_gate(0, 15, 2) && par_os_gate(0, 15, 3) && !par_os_gate(0, 15, 4) && !par_os_gate(0, 15, 6) && !par_os_gate(0, 14, 7)
           && !par_os_gate(0, 26, 0) && !par_os_gate(0, 27, 3) && !par_os_gate(1, 15, 2),
           "⑬b 版本先验：macOS 15.0 / 15.2 / 15.3 不写，15.4 / 15.6 / 14.7 / 26.0 / 27.3 与 iOS 15.2 照写");
    // ⑭ 不再有「全机学习」：只剩版本先验（⑬）决定不写；非 18.0–18.3 的系统一律照写
    VERIFY(!par_gate_or_learned(1, 26, 0) && !par_gate_or_learned(1, 27, 2) && !par_gate_or_learned(0, 15, 7) && par_gate_or_learned(1, 18, 2) && par_gate_or_learned(0, 15, 3),
           "⑭ 只有版本先验：iOS 26.0 / 27.2、macOS 15.7 照写，iOS 18.2、macOS 15.3 不写");
    // ⑮ 写归档崩溃现场（D-SKTJ：崩在 Metal serializeToURL 里）：一批的内容与目标路径状态先写进静态缓冲，崩溃处理器只在「正在序列化、且崩的就是写盘线程」时原样写出。
    //   期望按规则手写：两条计算管线 → 首行「2 条（渲染 0、网格 0、计算 2」、各一行「计算 」；目录在且可写、临时文件不在
    { char buf[3072], cd[] = "/tmp/t_pso_crumb.XXXXXX"; REQUIRE(mkdtemp(cd)); NSString *cdir = @(cd), *tmp = [cdir stringByAppendingPathComponent:@"t-crumb.metalarchive.tmp"];
      size_t n = par_crumb_fill(buf, sizeof buf, @"t-crumb.metalarchive", @[@[@"aaaaaaaaaaaaaaaa", descs[0]], @[@"bbbbbbbbbbbbbbbb", descs[1]]], cdir, tmp);
      NSString *t = [[NSString alloc] initWithBytes:buf length:n encoding:NSUTF8StringEncoding];
      NSUInteger lines = [t componentsSeparatedByString:@"\n"].count - 1, comp = [t componentsSeparatedByString:@" 计算 "].count - 1;
      VERIFY(t && [t containsString:@"2 条（渲染 0、网格 0、计算 2"] && comp == 2 && [t containsString:@"目录在可写"] && [t containsString:@"临时文件不在"] && lines == 4,
             "⑮a 一批的现场：%lu 行（期望 4）、计算行 %lu（期望 2）、目录在可写、临时文件不在", (unsigned long)lines, (unsigned long)comp);
      int fd[2]; REQUIRE(!pipe(fd)); fcntl(fd[0], F_SETFL, O_NONBLOCK);
      memcpy(g_par_crumb, buf, n); atomic_store(&g_par_crumb_n, n); g_par_ser_thr = pthread_self(); atomic_store(&g_par_in_ser, 1);
      s2a_par_crash_dump(fd[1]); char rb[4096]; ssize_t r1 = read(fd[0], rb, sizeof rb);
      __block ssize_t r2 = -2; dispatch_semaphore_t done = dispatch_semaphore_create(0); int rfd = fd[0], wfd = fd[1];   // 别的线程崩（写盘线程恰好在写）：不写
      dispatch_async(dispatch_get_global_queue(0, 0), ^{ s2a_par_crash_dump(wfd); char x[16]; r2 = read(rfd, x, sizeof x); dispatch_semaphore_signal(done); });
      dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
      atomic_store(&g_par_in_ser, 0); s2a_par_crash_dump(fd[1]); char y[16]; ssize_t r3 = read(fd[0], y, sizeof y);   // 不在序列化里：不写
      close(fd[0]); close(fd[1]);
      static const char head[] = "[s2a] 【红】 崩在 Metal 的管线归档序列化里（serializeToURL），正在写的这一批：\n";
      VERIFY(r1 == (ssize_t)(sizeof head - 1 + n) && !memcmp(rb, head, sizeof head - 1) && !memcmp(rb + sizeof head - 1, buf, n) && r2 < 0 && r3 < 0,
             "⑮b 崩溃转储：写盘线程在序列化时写出 %zd 字节（期望 %zu：首行 + 这一批逐字节）；别的线程 %zd、不在序列化里 %zd（期望都没有可读）", r1, sizeof head - 1 + n, r2, r3);
      rmdir(cd); }
    // ⑯ D-SKTJ / D-A2PJ：序列化失败时 Metal 不判空就碰 *error → 必须给真槽位；交回的指针失效 → 不能 retain / 读。期望：不崩、返回 NO、槽位非空
    { BOOL r; @autoreleasepool { r = par_serialize((id<MTLBinaryArchive>)[FakeArchive new], @"/tmp/t-fake.metalarchive"); }
      VERIFY(!r && g_fake_slot, "⑯ 序列化失败：error 给了真槽位（%d，应 1）、失效指针没人碰、返回 %d（应 0）", g_fake_slot != NULL, r); }
    // ⑰ 写归档只删自己的临时目录（11-30）：有包名的 Mac 宿主只看自己包名下的；写的期间别的程序在共用目录新建的必须留着，自己目录里新出现的删掉、之前就在的留着。
    //   没有包名的照旧看共用目录；容器里（iPhone）两处都是自己的
    { char gt[] = "/tmp/t_ga.XXXXXX"; REQUIRE(mkdtemp(gt)); NSString *base = [@(gt) stringByResolvingSymlinksInPath]; NSFileManager *fm = NSFileManager.defaultManager;
      NSString *own = [base stringByAppendingPathComponent:@"t.app/com.apple.gpuarchiver"], *sh = [base stringByAppendingPathComponent:@"com.apple.gpuarchiver"];
      NSArray *app = par_ga_dirs_of(@[base], @"t.app", 0), *bare = par_ga_dirs_of(@[base], nil, 0), *ios = par_ga_dirs_of(@[base], @"t.app", 1);
      VERIFY(app.count == 1 && [app[0][@"path"] hasSuffix:@"/t.app/com.apple.gpuarchiver"] && bare.count == 1 && ![bare[0][@"path"] containsString:@"t.app"] && ios.count == 2,
             "⑰a 看哪些目录：有包名的 Mac %lu 处（应 1，包名下）、没有包名 %lu 处（应 1，共用）、容器里 %lu 处（应 2）", (unsigned long)app.count, (unsigned long)bare.count, (unsigned long)ios.count);
      NSArray *was = par_ga_dirs(); g_par_ga_dirs = app;
      for (NSString *d in @[own, sh]) REQUIRE([fm createDirectoryAtPath:[d stringByAppendingPathComponent:@"gpuarchiver-old"] withIntermediateDirectories:YES attributes:nil error:nil]);
      NSSet *before = par_ga_list(0);
      for (NSString *d in @[own, sh]) REQUIRE([fm createDirectoryAtPath:[d stringByAppendingPathComponent:@"gpuarchiver-new"] withIntermediateDirectories:YES attributes:nil error:nil]);
      par_ga_remove_new(before, nil); g_par_ga_dirs = was;
      int o1 = [fm fileExistsAtPath:[own stringByAppendingPathComponent:@"gpuarchiver-old"]], o2 = [fm fileExistsAtPath:[own stringByAppendingPathComponent:@"gpuarchiver-new"]],
          s1 = [fm fileExistsAtPath:[sh stringByAppendingPathComponent:@"gpuarchiver-old"]], s2 = [fm fileExistsAtPath:[sh stringByAppendingPathComponent:@"gpuarchiver-new"]];
      VERIFY(o1 && !o2 && s1 && s2, "⑰b 自己目录：原有的留 %d（应 1）、新出现的留 %d（应 0）；共用目录：原有的留 %d、旁路进程新建的留 %d（应 1、1）", o1, o2, s1, s2);
      [fm removeItemAtPath:base error:nil]; }
    if (failures) { printf("✗ t_nvn_pso_batch：%u 项里 %u 项不符\n", checks, failures); return 1; }
    printf("✓ t_nvn_pso_batch：%u 项全过（70 条管线编进批、满批当场落盘、共 3 个批文件，按键全部取回；被杀只丢没满的批，下一局照命中；老版本的 .writing 与全机真崩标记都删掉、照常写；序列化失败不读 error、只计数；正常收局不留标记）\n", checks); return 0;
} }
