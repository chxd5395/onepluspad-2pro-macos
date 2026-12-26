// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#import "Queue.h"
#import "Submissions.h"

#include <pthread.h>

NS_ASSUME_NONNULL_BEGIN

@interface AdrenoCommandBuffer : _MTLCommandBuffer <MTLCommandBufferSPI, AdrenoWork> {
@public
    std::unique_ptr<Recording> _recording;
    pthread_t _Nullable _waiter;                       // who commits this and does not go on before it is scheduled
}
- (instancetype)initWithQueue:(AdrenoQueue *)queue device:(AdrenoDevice *)device retainedReferences:(BOOL)retained;
// Whether its scheduled handlers may run on this thread: a client's may want a lock that whoever commits holds.
- (bool)mayHandleHere;
@end

NS_ASSUME_NONNULL_END
