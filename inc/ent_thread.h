/*-----------------------------------------------------------------------------
 *   Copyright 2019 Fei Li
 * 
 *   Licensed under the Apache License, Version 2.0 (the "License");
 *   you may not use this file except in compliance with the License.
 *   You may obtain a copy of the License at
 * 
 *     http://www.apache.org/licenses/LICENSE-2.0
 * 
 *   Unless required by applicable law or agreed to in writing, software
 *   distributed under the License is distributed on an "AS IS" BASIS,
 *   WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *   See the License for the specific language governing permissions and
 *   limitations under the License.
 *
 *-----------------------------------------------------------------------------
 */
#ifndef  _ENT_THREAD_H_
#define  _ENT_THREAD_H_

#include "ent_comm.h"
#ifdef _WIN32
#include "windows.h"
#else

#endif

typedef void* ENT_THREAD;
typedef void* ENT_THREAD_ID;

#ifndef _WIN32
typedef void* ( *PTHREAD_START_ROUTINE)(void* );
#endif

#ifdef __cplusplus
extern "C" {
#endif

ENT_PUBLIC MSG_ID_T ENT_ThreadInit(ENT_THREAD* pthHandle);

ENT_PUBLIC MSG_ID_T ENT_ThreadDetachCreate(ENT_THREAD handle,PTHREAD_START_ROUTINE thProc,void* thData);

ENT_PUBLIC MSG_ID_T ENT_ThreadCreate(ENT_THREAD_ID* tid,ENT_THREAD handle,PTHREAD_START_ROUTINE thProc,void* thData);

/* Wait and reap return a library status, not the native callback result.
 * Positive ms waits for completion; ms <= 0 waits without a timeout.
 * Success clears tid; timeout retains the same tid for retry. On POSIX,
 * callback return and pthread_exit both publish completion, then the
 * owner joins the native thread before releasing its record. */
ENT_PUBLIC MSG_ID_T ENT_ThreadWaitById(ENT_THREAD_ID* tid,ENT_THREAD handle,int ms);

/* Close drains entered calls; callers must prevent new calls once close begins.
 * A close that reaps a thread whose start wait failed returns
 * ENT_THRD_CREATE_FAILED with the context preserved; retrying the close once
 * it has no records left returns ENT_SYS_NORMAL and consumes the handle. */
ENT_PUBLIC MSG_ID_T ENT_ThreadClose(ENT_THREAD handle);

#ifdef __cplusplus
}
#endif

#endif
