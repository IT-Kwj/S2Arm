// SPDX-License-Identifier: Apache-2.0
#include "../../native/capacity_affinity.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <pthread.h>
#include <sched.h>
#include <string>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vector>

static cpu_set_t allowed, main_mask, recorder_mask;
static int creator;
static void expect_mask(const cpu_set_t &expected) {
    cpu_set_t actual;
    assert(!sched_getaffinity(0,sizeof(actual),&actual) && CPU_EQUAL(&actual,&expected));
}
static void *record(void *) {
    pthread_setname_np(pthread_self(),"rec ) worker");
    expect_mask(main_mask);
    s2a_capacity_enter_recorder(creator);
    expect_mask(recorder_mask);
    s2a_capacity_leave(1);
    expect_mask(allowed);
    return nullptr;
}
int main(int argc,char **argv) {
    assert(argc==2);
    const std::string root=argv[1];
    assert(!mkdir(root.c_str(),0700));
    setenv("S2A_TEST_CPU_ROOT",root.c_str(),1);
    setenv("S2A_TEST_DEBUG_GATE","1",1);
    setenv("S2A_DEBUG_CAPACITY_AFFINITY","split",1);
    cpu_set_t full; assert(!sched_getaffinity(0,sizeof(full),&full));
    CPU_ZERO(&allowed); CPU_ZERO(&main_mask); CPU_ZERO(&recorder_mask);
    std::vector<int> ids;
    for (int i=0;i<CPU_SETSIZE && ids.size()<8;++i) if (CPU_ISSET(i,&full)) ids.push_back(i);
    assert(ids.size()>=3);
    // Exercise 1+3+4 when available, and retain inheritance coverage on smaller hosts.
    const size_t middle = ids.size()>=8 ? 4 : ids.size()-2;
    for (int i:ids) CPU_SET(i,&allowed);
    for (size_t i=middle; i+1<ids.size(); ++i) CPU_SET(ids[i],&recorder_mask);
    const long configured=sysconf(_SC_NPROCESSORS_CONF);
    for (int i=0;i<configured;++i) {
        std::string path=root+"/cpu"+std::to_string(i);
        assert(!mkdir(path.c_str(),0700));
        const int value=i==ids.back() ? 1000 : CPU_ISSET(i,&recorder_mask) ? 750 : 500;
        std::ofstream capacity(path+"/cpu_capacity"); capacity<<value;
        assert(capacity.good());
    }
    CPU_SET(ids.back(),&main_mask);
    assert(!sched_setaffinity(0,sizeof(allowed),&allowed));
    creator=static_cast<int>(syscall(SYS_gettid));
    s2a_capacity_enter(0); expect_mask(main_mask);
    pthread_t worker; assert(!pthread_create(&worker,nullptr,record,nullptr));
    assert(!pthread_join(worker,nullptr));
    s2a_capacity_leave(0); expect_mask(allowed);
}
