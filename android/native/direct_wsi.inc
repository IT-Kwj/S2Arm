// VI logical images are independent of Android's BufferQueue image count.
// Included after raw()/adapt_allocator(): all driver calls stay private here.
#include "direct_wsi_plan.h"
#include <time.h>
#define WSI_HOST_IMAGES 16
static int maintenance_instance, maintenance_device;
static VkPhysicalDevice wsi_physical;
static uint32_t wsi_family;
static pthread_mutex_t wsi_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wsi_changed = PTHREAD_COND_INITIALIZER;
struct vi_slot { VkImage image; VkDeviceMemory memory; VkCommandBuffer command; VkFence copied; int acquired; uint32_t host_index; };
struct vi_host_image { VkImage image; VkSemaphore ready; VkFence presented; int pending; };
struct vi_chain {
    // detached：窗口已撤销，宿主交换链拆了（native=0、host_count=0）；客体的逻辑图（slots）照旧在，回前台在客体线程重建。
    int live, poisoned, detached; VkDevice device; VkSwapchainKHR native; VkSurfaceKHR surface;
    VkSwapchainCreateInfoKHR ci;   // 客体建链参数（去掉指针字段），重建宿主交换链用
    VkExtent2D extent, host_extent; VkRect2D destination; VkFormat format;
    VkCommandPool pool; unsigned next, host_count, last_copy; int copy_pending;
    const VkAllocationCallbacks *allocator;
    struct vi_slot slots[S2A_VI_IMAGES];
    struct vi_host_image images[WSI_HOST_IMAGES];
};
static struct vi_chain vi_chains[4];
#define WAPI(n) ((PFN_##n)raw(#n))
static struct vi_chain *vi_find(VkSwapchainKHR handle) {
    for (unsigned j=0;j<4;j++) if (vi_chains[j].live && handle==(VkSwapchainKHR)(uintptr_t)&vi_chains[j]) return &vi_chains[j];
    return NULL;
}
static int vi_image(VkImage image) {
    for (unsigned j=0;j<4;j++) if (vi_chains[j].live)
        for (unsigned k=0;k<S2A_VI_IMAGES;k++) if (vi_chains[j].slots[k].image==image) return 1;
    return 0;
}
static VkResult vi_wait(VkDevice d, VkFence f, uint64_t timeout) {
    return WAPI(vkWaitForFences)(d,1,&f,VK_TRUE,timeout);
}
// 客体可能带着无限超时停在 acquire / present 里，而这两条路径都持有 WSI 锁；
// 单次持锁必须有上界，否则终止清场只能等到 watchdog 直接 _exit(124)。
#define WSI_STEP_NS 100000000ull   // 单次持锁上限：驱动等待与 WSI 锁都按这一步切分
static uint64_t wsi_wait(uint64_t timeout) {
    return timeout > WSI_STEP_NS ? WSI_STEP_NS : timeout;
}
static uint64_t wsi_now_ns(void) {
    struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
}
enum vi_wait_mode { VI_WAIT_LIVE, VI_WAIT_TERMINAL };
static uint64_t wsi_deadline(uint64_t timeout) {
    uint64_t now=wsi_now_ns();
    return timeout==UINT64_MAX || timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
}
static uint64_t wsi_remaining(uint64_t deadline) {
    if(deadline==UINT64_MAX)return UINT64_MAX;
    uint64_t now=wsi_now_ns();
    return now<deadline?deadline-now:0;
}
// Poll present completion with one absolute deadline. A wrapper-stage timeout
// alone does not identify a driver wait as the cause. Terminal retirement must
// finish admitted work despite the closed guest gate.
static VkResult vi_poll_present(struct vi_chain *c,unsigned index,uint64_t deadline,enum vi_wait_mode mode) {
    for(;;){
        VkResult st=WAPI(vkGetFenceStatus)(c->device,c->images[index].presented);
        if(st==VK_SUCCESS){c->images[index].pending=0;return VK_SUCCESS;}
        if(st!=VK_NOT_READY){c->poisoned=1;return st;}
        if(mode==VI_WAIT_LIVE && VK_GUEST_STOPPED())return VK_TIMEOUT;
        uint64_t remaining=wsi_remaining(deadline);
        if(!remaining)return VK_TIMEOUT;
        uint64_t sleep=remaining<1000000ull?remaining:1000000ull;
        struct timespec delay={0,(long)sleep};
        nanosleep(&delay,NULL);
    }
}
static VkResult vi_wait_copied(struct vi_chain *c,VkFence fence,uint64_t deadline,enum vi_wait_mode mode) {
    for(;;){
        if(mode==VI_WAIT_LIVE && VK_GUEST_STOPPED())return VK_TIMEOUT;
        uint64_t remaining=wsi_remaining(deadline);
        VkResult r=vi_wait(c->device,fence,wsi_wait(remaining));
        if(r!=VK_TIMEOUT)return r;
        if(!wsi_remaining(deadline))return VK_TIMEOUT;
    }
}
static VkResult vi_retire(struct vi_chain *c,uint64_t deadline,enum vi_wait_mode mode) {
    if(c->poisoned)return VK_ERROR_DEVICE_LOST;
    VkResult r=VK_SUCCESS;
    for(unsigned j=0;j<S2A_VI_IMAGES && r==VK_SUCCESS;j++)
        if(c->slots[j].copied)r=vi_wait_copied(c,c->slots[j].copied,deadline,mode);
    for(unsigned j=0;j<c->host_count && r==VK_SUCCESS;j++)
        if(c->images[j].pending)r=vi_poll_present(c,j,deadline,mode);
    for(unsigned j=0;j<S2A_VI_IMAGES && r==VK_SUCCESS;j++)if(c->slots[j].acquired){
        uint32_t index=c->slots[j].host_index;
        VkReleaseSwapchainImagesInfoEXT release={.sType=VK_STRUCTURE_TYPE_RELEASE_SWAPCHAIN_IMAGES_INFO_EXT,
            .swapchain=c->native,.imageIndexCount=1,.pImageIndices=&index};
        r=WAPI(vkReleaseSwapchainImagesEXT)(c->device,&release);
        if(r==VK_SUCCESS)c->slots[j].acquired=0;
    }
    return r;
}
static void vi_destroy_host_images(struct vi_chain *c,struct vi_host_image *images,unsigned n) {
    for (unsigned j=0;j<n;j++) {
        if(images[j].ready) WAPI(vkDestroySemaphore)(c->device,images[j].ready,c->allocator);
        if(images[j].presented) WAPI(vkDestroyFence)(c->device,images[j].presented,c->allocator);
        images[j]=(struct vi_host_image){0};
    }
}
static void vi_dispose(struct vi_chain *c) {
    const VkAllocationCallbacks *a=c->allocator; VkDevice d=c->device;
    vi_destroy_host_images(c,c->images,c->host_count);
    if(c->pool) WAPI(vkDestroyCommandPool)(d,c->pool,a);
    for (unsigned j=0;j<S2A_VI_IMAGES;j++) {
        if(c->slots[j].copied) WAPI(vkDestroyFence)(d,c->slots[j].copied,a);
        if(c->slots[j].image) WAPI(vkDestroyImage)(d,c->slots[j].image,a);
        if(c->slots[j].memory) WAPI(vkFreeMemory)(d,c->slots[j].memory,a);
    }
    if(c->native) WAPI(vkDestroySwapchainKHR)(d,c->native,a);
    memset(c,0,sizeof *c); pthread_cond_broadcast(&wsi_changed);
}
// 宿主交换链：建在当前宿主 surface 上，客体的逻辑图拷进去上屏。客体建链时建一次；窗口撤销后拆掉，回前台按 c->ci 重建。
static VkResult vi_attach_native(struct vi_chain *c,VkSurfaceKHR host,VkSwapchainKHR old_native) {
    VkDevice d=c->device; const VkAllocationCallbacks *a=c->allocator;
    VkSurfaceCapabilitiesKHR caps;
    VkResult r=WAPI(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)(wsi_physical,host,&caps); if(r!=VK_SUCCESS)return r;
    if(!(caps.supportedUsageFlags&VK_IMAGE_USAGE_TRANSFER_DST_BIT))return VK_ERROR_FORMAT_NOT_SUPPORTED;
    if(!(caps.supportedTransforms&VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR))return VK_ERROR_FEATURE_NOT_PRESENT;
    c->host_extent=caps.currentExtent.width==UINT32_MAX?c->extent:caps.currentExtent;
    if(!s2a_vi_fit(c->extent,c->host_extent,&c->destination))return VK_ERROR_INITIALIZATION_FAILED;
    VkSwapchainCreateInfoKHR native=c->ci;
    native.surface=host;native.minImageCount=caps.minImageCount; native.imageExtent=c->host_extent;
    // The compositor applies display rotation. Copying an unrotated logical
    // image into a pre-rotated native buffer would rotate the picture twice.
    native.preTransform=VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;native.oldSwapchain=old_native;
    native.imageUsage=VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    native.compositeAlpha=(caps.supportedCompositeAlpha&VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)?VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR:VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    r=WAPI(vkCreateSwapchainKHR)(d,&native,a,&c->native);if(r!=VK_SUCCESS){c->native=VK_NULL_HANDLE;return r;}
    uint32_t n=0;r=WAPI(vkGetSwapchainImagesKHR)(d,c->native,&n,NULL);
    if(r==VK_SUCCESS && (!n||n>WSI_HOST_IMAGES))r=VK_ERROR_TOO_MANY_OBJECTS;
    VkImage images[WSI_HOST_IMAGES];if(r==VK_SUCCESS)r=WAPI(vkGetSwapchainImagesKHR)(d,c->native,&n,images);
    VkSemaphoreCreateInfo si={.sType=VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fi={.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if(r==VK_SUCCESS)c->host_count=n;
    for(unsigned j=0;r==VK_SUCCESS && j<n;j++){
        c->images[j]=(struct vi_host_image){.image=images[j]};
        r=WAPI(vkCreateSemaphore)(d,&si,a,&c->images[j].ready);
        if(r==VK_SUCCESS)r=WAPI(vkCreateFence)(d,&fi,a,&c->images[j].presented);
    }
    if(r!=VK_SUCCESS){
        vi_destroy_host_images(c,c->images,c->host_count);c->host_count=0;
        WAPI(vkDestroySwapchainKHR)(d,c->native,a);c->native=VK_NULL_HANDLE;return r;
    }
    c->detached=0;
    return VK_SUCCESS;
}
static VkResult vi_create(VkDevice d,const VkSwapchainCreateInfoKHR *info,const VkAllocationCallbacks *allocator,VkSwapchainKHR *out) {
    if (!info || !out || info->sType!=VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR) return VK_ERROR_INITIALIZATION_FAILED;
    if (!maintenance_device || info->pNext || info->flags || info->minImageCount!=S2A_VI_IMAGES ||
        info->imageArrayLayers!=1 || info->imageSharingMode!=VK_SHARING_MODE_EXCLUSIVE ||
        info->preTransform!=VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) return VK_ERROR_FEATURE_NOT_PRESENT;
    if(info->imageFormat!=VK_FORMAT_R8G8B8A8_UNORM && info->imageFormat!=VK_FORMAT_B8G8R8A8_UNORM &&
        info->imageFormat!=VK_FORMAT_R8G8B8A8_SRGB && info->imageFormat!=VK_FORMAT_B8G8R8A8_SRGB) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    if(info->surface!=GUEST_SURFACE)return VK_ERROR_SURFACE_LOST_KHR;
    const VkAllocationCallbacks *a; VkResult r=adapt_allocator(allocator,&a); if(r!=VK_SUCCESS)return r;
    VkFormatProperties fp; WAPI(vkGetPhysicalDeviceFormatProperties)(wsi_physical,info->imageFormat,&fp);
    if((fp.optimalTilingFeatures&(VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))!=
        (VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))return VK_ERROR_FORMAT_NOT_SUPPORTED;
    pthread_mutex_lock(&wsi_mutex);
    struct vi_chain *old=info->oldSwapchain?vi_find(info->oldSwapchain):NULL;
    if(info->oldSwapchain && !old){pthread_mutex_unlock(&wsi_mutex);return VK_ERROR_INITIALIZATION_FAILED;}
    struct vi_chain *c=NULL;for(unsigned j=0;j<4;j++)if(!vi_chains[j].live){c=&vi_chains[j];break;}
    if(!c){pthread_mutex_unlock(&wsi_mutex);return VK_ERROR_TOO_MANY_OBJECTS;}
    memset(c,0,sizeof *c);c->live=1;c->device=d;c->allocator=a;c->surface=info->surface;c->format=info->imageFormat;c->extent=info->imageExtent;
    c->ci=*info;c->ci.pNext=NULL;c->ci.queueFamilyIndexCount=0;c->ci.pQueueFamilyIndices=NULL;c->ci.oldSwapchain=VK_NULL_HANDLE;
    // 窗口撤销期间建链（客体冻结前一刻 / 刚解冻还没重建）：先只建逻辑图，宿主交换链等 acquire 时重建
    if(surface)r=vi_attach_native(c,surface,old && !old->detached?old->native:VK_NULL_HANDLE);
    else{c->detached=1;r=VK_SUCCESS;}
    if(r!=VK_SUCCESS)goto failed;
    VkCommandPoolCreateInfo pi={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,.queueFamilyIndex=wsi_family};
    r=WAPI(vkCreateCommandPool)(d,&pi,a,&c->pool);if(r!=VK_SUCCESS)goto failed;
    VkCommandBufferAllocateInfo cai={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=c->pool,.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY,.commandBufferCount=S2A_VI_IMAGES};
    VkCommandBuffer commands[S2A_VI_IMAGES];r=WAPI(vkAllocateCommandBuffers)(d,&cai,commands);if(r!=VK_SUCCESS)goto failed;
    VkPhysicalDeviceMemoryProperties memory;WAPI(vkGetPhysicalDeviceMemoryProperties)(wsi_physical,&memory);
    VkFenceCreateInfo fi={.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,.flags=VK_FENCE_CREATE_SIGNALED_BIT};
    for(unsigned j=0;j<S2A_VI_IMAGES;j++){
        struct vi_slot *s=&c->slots[j];s->command=commands[j];
        VkImageCreateInfo ii={.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,.imageType=VK_IMAGE_TYPE_2D,.format=c->format,
            .extent={c->extent.width,c->extent.height,1},.mipLevels=1,.arrayLayers=1,.samples=VK_SAMPLE_COUNT_1_BIT,
            .tiling=VK_IMAGE_TILING_OPTIMAL,.usage=info->imageUsage|VK_IMAGE_USAGE_TRANSFER_SRC_BIT,.sharingMode=VK_SHARING_MODE_EXCLUSIVE};
        r=WAPI(vkCreateImage)(d,&ii,a,&s->image);if(r!=VK_SUCCESS)goto failed;
        VkMemoryRequirements req;WAPI(vkGetImageMemoryRequirements)(d,s->image,&req);
        unsigned type=0;while(type<memory.memoryTypeCount && (!(req.memoryTypeBits&(1u<<type)) || !(memory.memoryTypes[type].propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)))type++;
        if(type==memory.memoryTypeCount){r=VK_ERROR_OUT_OF_DEVICE_MEMORY;goto failed;}
        VkMemoryAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=req.size,.memoryTypeIndex=type};
        r=WAPI(vkAllocateMemory)(d,&ai,a,&s->memory);if(r!=VK_SUCCESS)goto failed;
        r=WAPI(vkBindImageMemory)(d,s->image,s->memory,0);if(r!=VK_SUCCESS)goto failed;
        r=WAPI(vkCreateFence)(d,&fi,a,&s->copied);if(r!=VK_SUCCESS)goto failed;
    }
    *out=(VkSwapchainKHR)(uintptr_t)c;
    fprintf(stderr,"[vk-direct] VI交换链：客体3图 %ux%u；Android %u图 %ux%u；等比区域 %d,%d %ux%u，present fence启用%s\n",
        c->extent.width,c->extent.height,c->host_count,c->host_extent.width,c->host_extent.height,c->destination.offset.x,c->destination.offset.y,
        c->destination.extent.width,c->destination.extent.height,c->detached?"（窗口已撤销：宿主交换链回前台再建）":"");
    pthread_mutex_unlock(&wsi_mutex);return VK_SUCCESS;
failed:
    vi_dispose(c);pthread_mutex_unlock(&wsi_mutex);return r;
}
static VkResult vi_images(VkDevice d,VkSwapchainKHR chain,uint32_t *count,VkImage *images){
    if(!count)return VK_ERROR_INITIALIZATION_FAILED;
    pthread_mutex_lock(&wsi_mutex);struct vi_chain *c=vi_find(chain);
    if(!c||c->device!=d){pthread_mutex_unlock(&wsi_mutex);return VK_ERROR_INITIALIZATION_FAILED;}
    VkResult r=VK_SUCCESS;
    if(!images)*count=S2A_VI_IMAGES;
    else{unsigned n=*count<S2A_VI_IMAGES?*count:S2A_VI_IMAGES;for(unsigned j=0;j<n;j++)images[j]=c->slots[j].image;*count=n;if(n<S2A_VI_IMAGES)r=VK_INCOMPLETE;}
    pthread_mutex_unlock(&wsi_mutex);return r;
}
// 每次最多持 WSI 锁 100 ms 再放回，按客体给的超时继续等：客体用无限超时停在 acquire 里时，
// 收尾线程仍能拿到锁完成排空；客体语义不变（只有它自己的超时到期才收到 VK_TIMEOUT）。
static int vi_reattach(void);   // direct_vk.c：回前台后在客体线程上重建宿主 surface 与交换链
static VkResult vi_detach_native(struct vi_chain *c,uint64_t deadline);
#define WSI_REATTACH_POLL_NS 5000000ull
#define WINDOW_REBUILD_NS 500000000ull
static VkResult vi_acquire(VkDevice d,VkSwapchainKHR chain,uint64_t timeout,VkSemaphore sem,VkFence fence,uint32_t *index){
    if(!index || (!sem&&!fence))return VK_ERROR_INITIALIZATION_FAILED;
    const uint64_t deadline=wsi_deadline(timeout);
    for(;;){
        VkResult r=VK_TIMEOUT;
        note_call_stage("acquire: 等 WSI 锁");
        pthread_mutex_lock(&wsi_mutex);
        struct vi_chain *c=vi_find(chain);
        int detached=c && c->detached;
        pthread_mutex_unlock(&wsi_mutex);
        // 窗口撤销后（切后台）：有新窗口就在本线程重建宿主交换链；还没有就按客体的超时等，不报错（Switch 上切后台游戏只是停住）
        if(detached){
            note_call_stage("acquire: 等窗口回来重建交换链");
            if(!vi_reattach()){
                if(VK_GUEST_STOPPED())return VK_ERROR_INITIALIZATION_FAILED;
                if(!timeout)return VK_NOT_READY;
                uint64_t remaining=wsi_remaining(deadline);
                if(!remaining)return VK_TIMEOUT;
                struct timespec delay={0,(long)(remaining<WSI_REATTACH_POLL_NS?remaining:WSI_REATTACH_POLL_NS)};
                nanosleep(&delay,NULL);
                continue;
            }
        }
        pthread_mutex_lock(&wsi_mutex);
        c=vi_find(chain);
        if(!c||c->device!=d||c->poisoned){pthread_mutex_unlock(&wsi_mutex);return VK_ERROR_INITIALIZATION_FAILED;}
        if(VK_GUEST_STOPPED()){pthread_mutex_unlock(&wsi_mutex);return VK_ERROR_INITIALIZATION_FAILED;}
        if(c->detached){pthread_mutex_unlock(&wsi_mutex);continue;}   // 重建后又被撤销：回到上面等
        unsigned v=c->next%S2A_VI_IMAGES;struct vi_slot *s=&c->slots[v];
        // One outstanding acquire is the advertised minimum guarantee (3-3+1).
        int busy=0;for(unsigned j=0;j<S2A_VI_IMAGES;j++)if(c->slots[j].acquired){busy=1;break;}
        if(busy){pthread_mutex_unlock(&wsi_mutex);if(!timeout)return VK_NOT_READY;r=VK_TIMEOUT;}
        else if(timeout && !wsi_remaining(deadline)){pthread_mutex_unlock(&wsi_mutex);return VK_TIMEOUT;}
        else{
            uint64_t step_deadline=wsi_deadline(WSI_STEP_NS);
            if(deadline<step_deadline)step_deadline=deadline;
            // A guest can reuse one acquire semaphore every frame. Its previous GPU
            // wait must have completed before the loader signals it again. Waiting only
            // this slot's fence proves completion three frames back, which is too old.
            // Other host images may be available while a prior present remains
            // pending. Its resources are retired before their actual next use.
            r=VK_SUCCESS;
            note_call_stage("acquire: 等拷贝 fence");
            if(r==VK_SUCCESS && c->copy_pending)r=vi_wait_copied(c,c->slots[c->last_copy].copied,step_deadline,VI_WAIT_LIVE);
            if(r==VK_SUCCESS)r=vi_wait_copied(c,s->copied,step_deadline,VI_WAIT_LIVE);
            note_call_stage("acquire: 驱动 vkAcquireNextImageKHR");
            uint32_t h=0;if(r==VK_SUCCESS)r=WAPI(vkAcquireNextImageKHR)(d,c->native,wsi_remaining(step_deadline),sem,fence,&h);
            note_call_stage("acquire: 宿主图 present fence");
            if((r==VK_SUCCESS||r==VK_SUBOPTIMAL_KHR)&&h<c->host_count){
                // Success already submitted the caller's semaphore/fence signal.
                // Record ownership immediately; never turn it into a retryable
                // timeout or forget it if stop races with present retirement.
                s->acquired=1;s->host_index=h;*index=v;c->next++;
            }else if(r==VK_SUCCESS||r==VK_SUBOPTIMAL_KHR){c->poisoned=1;r=VK_ERROR_INITIALIZATION_FAILED;}
            else if(r==VK_ERROR_OUT_OF_DATE_KHR){
                // 窗口尺寸 / 方向变了：本线程拆了宿主交换链，回到循环开头按新窗口重建，客体照常拿到图
                note_call_stage("acquire: 宿主交换链过期，拆了重建");
                r=vi_detach_native(c,wsi_deadline(WINDOW_REBUILD_NS));
                if(r==VK_SUCCESS)r=VK_TIMEOUT;   // 当作这一步没拿到，继续循环
            }
            pthread_mutex_unlock(&wsi_mutex);
        }
        if(r!=VK_TIMEOUT)return r;
        if(timeout==0)return VK_NOT_READY;
        if(!wsi_remaining(deadline))return VK_TIMEOUT;
    }
}
static _Atomic unsigned vi_dropped_frames;
// 持 wsi_mutex 进入，返回前放锁。q 是客体自己传进来的队列（由客体保证外部同步），只提交一个只等待不干活的 submit。
static VkResult vi_present_dropped(VkQueue q,const VkPresentInfoKHR *info,struct vi_chain *c,struct vi_slot *s){
    VkPipelineStageFlags stages[32];for(unsigned j=0;j<info->waitSemaphoreCount;j++)stages[j]=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkResult r=WAPI(vkResetFences)(c->device,1,&s->copied);
    VkSubmitInfo submit={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.waitSemaphoreCount=info->waitSemaphoreCount,.pWaitSemaphores=info->pWaitSemaphores,.pWaitDstStageMask=stages};
    if(r==VK_SUCCESS)r=WAPI(vkQueueSubmit)(q,1,&submit,s->copied);
    if(r==VK_SUCCESS){s->acquired=0;c->last_copy=(unsigned)(s-c->slots);c->copy_pending=1;pthread_cond_broadcast(&wsi_changed);}
    else c->poisoned=1;
    if(info->pResults)info->pResults[0]=r;
    pthread_mutex_unlock(&wsi_mutex);
    if(r==VK_SUCCESS && atomic_fetch_add(&vi_dropped_frames,1)<4)
        fprintf(stderr,"[vk-direct] 窗口已撤销：这一帧没有宿主图可上屏，丢帧（已消化客体等待信号量）\n");
    return r;
}
static VkResult vi_present(VkQueue q,const VkPresentInfoKHR *info){
    if(!info||info->pNext||info->swapchainCount!=1||!info->pSwapchains||!info->pImageIndices||info->waitSemaphoreCount>32)return VK_ERROR_FEATURE_NOT_PRESENT;
    note_call_stage("present: 等 WSI 锁");
    struct vi_chain *c;struct vi_slot *s;struct vi_host_image *h;
    for(;;){
        pthread_mutex_lock(&wsi_mutex);c=vi_find(info->pSwapchains[0]);uint32_t v=info->pImageIndices[0];
        if(!c||v>=S2A_VI_IMAGES||!c->slots[v].acquired||c->poisoned){pthread_mutex_unlock(&wsi_mutex);return VK_ERROR_INITIALIZATION_FAILED;}
        s=&c->slots[v];
        // 这张逻辑图 acquire 时对应的宿主图已随窗口撤销拆掉（或交换链此刻没有宿主图）：这一帧没有地方上屏。
        //   照样消化客体的等待信号量（不然它下一帧再被 signal 就是对已 signal 的二值信号量重复 signal），丢帧、回成功。
        if(c->detached||s->host_index>=c->host_count)return vi_present_dropped(q,info,c,s);
        h=&c->images[s->host_index];
        // Acquire owns this image and its signal even if the previous present
        // fence is not yet retired. Wait only before reusing that image's
        // ready semaphore/present fence, not before returning acquire success.
        if(!h->pending)break;
        VkResult retired=vi_poll_present(c,s->host_index,wsi_deadline(WSI_STEP_NS),VI_WAIT_LIVE);
        if(retired==VK_SUCCESS)break;
        pthread_mutex_unlock(&wsi_mutex);
        if(retired!=VK_TIMEOUT || VK_GUEST_STOPPED())return retired;
        // QueuePresent has no caller timeout. Release the WSI lock every step
        // so terminal shutdown can take over the already acquired image.
    }
    VkResult r=WAPI(vkResetCommandBuffer)(s->command,0);if(r!=VK_SUCCESS)goto done;
    note_call_stage("present: 录制拷贝命令");
    VkCommandBufferBeginInfo bi={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    r=WAPI(vkBeginCommandBuffer)(s->command,&bi);if(r!=VK_SUCCESS)goto done;
    VkImageSubresourceRange range={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    VkImageMemoryBarrier barriers[2]={
        {.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT,.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT,
         .oldLayout=VK_IMAGE_LAYOUT_GENERAL,.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.image=s->image,.subresourceRange=range},
        {.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED,.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         .srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.image=h->image,.subresourceRange=range}};
    WAPI(vkCmdPipelineBarrier)(s->command,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,NULL,0,NULL,2,barriers);
    if(c->destination.extent.width!=c->host_extent.width||c->destination.extent.height!=c->host_extent.height){
        VkClearColorValue black={{0,0,0,1}};WAPI(vkCmdClearColorImage)(s->command,h->image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,&black,1,&range);
        VkMemoryBarrier order={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER,.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT};
        WAPI(vkCmdPipelineBarrier)(s->command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&order,0,NULL,0,NULL);
    }
    VkImageBlit blit={.srcSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1}};
    blit.srcOffsets[1]=(VkOffset3D){c->extent.width,c->extent.height,1};
    blit.dstOffsets[0]=(VkOffset3D){c->destination.offset.x,c->destination.offset.y,0};
    blit.dstOffsets[1]=(VkOffset3D){c->destination.offset.x+(int32_t)c->destination.extent.width,c->destination.offset.y+(int32_t)c->destination.extent.height,1};
    WAPI(vkCmdBlitImage)(s->command,s->image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,h->image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&blit,VK_FILTER_LINEAR);
    barriers[0].srcAccessMask=VK_ACCESS_TRANSFER_READ_BIT;barriers[0].dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
    barriers[0].oldLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;barriers[0].newLayout=VK_IMAGE_LAYOUT_GENERAL;
    barriers[1].srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;barriers[1].dstAccessMask=0;
    barriers[1].oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;barriers[1].newLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    WAPI(vkCmdPipelineBarrier)(s->command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,NULL,0,NULL,2,barriers);
    r=WAPI(vkEndCommandBuffer)(s->command);if(r!=VK_SUCCESS)goto done;
    r=WAPI(vkResetFences)(c->device,1,&s->copied);if(r!=VK_SUCCESS)goto done;
    VkPipelineStageFlags stages[32];for(unsigned j=0;j<info->waitSemaphoreCount;j++)stages[j]=VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submit={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.waitSemaphoreCount=info->waitSemaphoreCount,.pWaitSemaphores=info->pWaitSemaphores,
        .pWaitDstStageMask=stages,.commandBufferCount=1,.pCommandBuffers=&s->command,.signalSemaphoreCount=1,.pSignalSemaphores=&h->ready};
    note_call_stage("present: 提交拷贝命令");
    r=WAPI(vkQueueSubmit)(q,1,&submit,s->copied);if(r!=VK_SUCCESS)goto done;
    c->last_copy=(unsigned)(s-c->slots);c->copy_pending=1;
    r=WAPI(vkResetFences)(c->device,1,&h->presented);if(r!=VK_SUCCESS)goto done;
    VkSwapchainPresentFenceInfoEXT finish={.sType=VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT,.swapchainCount=1,.pFences=&h->presented};
    VkPresentInfoKHR native={.sType=VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,.pNext=&finish,.waitSemaphoreCount=1,.pWaitSemaphores=&h->ready,
        .swapchainCount=1,.pSwapchains=&c->native,.pImageIndices=&s->host_index};
    note_call_stage("present: 驱动 vkQueuePresentKHR");
    r=WAPI(vkQueuePresentKHR)(q,&native);
    if(r==VK_SUCCESS||r==VK_SUBOPTIMAL_KHR){h->pending=1;s->acquired=0;count_present();pthread_cond_broadcast(&wsi_changed);}
done:
    if(info->pResults)info->pResults[0]=r;
    if(r<0)c->poisoned=1;
    pthread_mutex_unlock(&wsi_mutex);return r;
}
static VkResult vi_destroy(VkDevice d,VkSwapchainKHR chain,const VkAllocationCallbacks *allocator){
    if(!chain)return VK_SUCCESS;
    const VkAllocationCallbacks *a;VkResult r=adapt_allocator(allocator,&a);
    if(r!=VK_SUCCESS)return r;
    pthread_mutex_lock(&wsi_mutex);struct vi_chain *c=vi_find(chain);
    if(!c||c->device!=d||c->allocator!=a){pthread_mutex_unlock(&wsi_mutex);return VK_ERROR_INITIALIZATION_FAILED;}
    r=vi_retire(c,wsi_deadline(30000000000ull),VI_WAIT_LIVE);
    if(r==VK_SUCCESS)vi_dispose(c);
    pthread_mutex_unlock(&wsi_mutex);return r;
}
// 窗口撤销（surfaceDestroyed 的 UI 线程，或 acquire 遇到 OUT_OF_DATE 的客体线程；持 wsi_mutex）：等这条链已交的拷贝与上屏完成，
//   拆宿主交换链与宿主图的信号量 / fence。逻辑图与客体句柄不动。UI 线程上 host_side=1，驱动的分配回调走本地分配。
static VkResult vi_detach_native(struct vi_chain *c,uint64_t deadline){
    if(c->detached)return VK_SUCCESS;
    VkResult r=VK_SUCCESS;
    for(unsigned j=0;j<S2A_VI_IMAGES && r==VK_SUCCESS;j++)
        if(c->slots[j].copied)r=vi_wait_copied(c,c->slots[j].copied,deadline,VI_WAIT_TERMINAL);
    for(unsigned j=0;j<c->host_count && r==VK_SUCCESS;j++)
        if(c->images[j].pending)r=vi_poll_present(c,j,deadline,VI_WAIT_TERMINAL);
    if(r!=VK_SUCCESS)return r;
    if(c->native)WAPI(vkDestroySwapchainKHR)(c->device,c->native,c->allocator);
    vi_destroy_host_images(c,c->images,c->host_count);
    for(unsigned j=0;j<S2A_VI_IMAGES;j++)if(c->slots[j].acquired)c->slots[j].host_index=UINT32_MAX;
    c->host_count=0;c->native=VK_NULL_HANDLE;c->detached=1;c->copy_pending=0;
    pthread_cond_broadcast(&wsi_changed);
    return VK_SUCCESS;
}
static int vi_live(void){for(unsigned j=0;j<4;j++)if(vi_chains[j].live)return 1;return 0;}
#undef WAPI
