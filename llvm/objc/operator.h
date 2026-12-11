// What every header `objc headers` makes starts from: the types iOS's APIs use, and NSObject. A program's Objective-C
// messages go to iOS through the app (liboperator-objc, linked by clang): each object is a handle there.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef bool BOOL;
#define YES ((BOOL)1)
#define NO ((BOOL)0)
#ifndef nil
#define nil ((id)0)
#endif
#ifndef Nil
#define Nil ((Class)0)
#endif
typedef long NSInteger;
typedef unsigned long NSUInteger;
typedef double CGFloat;
typedef double NSTimeInterval;
typedef uint16_t unichar;

// iOS calling the program back (a delegate, a control's target, a block): each call is answered while the program
// waits for something from iOS, its messages and these. operator_wait answers calls for up to `seconds` (forever if
// negative); operator_run answers them until the program is stopped, for a program whose work is in its callbacks.
void operator_wait(double seconds);
void operator_run(void);
#if defined(__BLOCKS__)
void *_Block_copy(const void *block);
void _Block_release(const void *block);
#define Block_copy(block) ((__typeof__(block))_Block_copy((const void *)(block)))
#define Block_release(block) _Block_release((const void *)(block))
#endif

#ifdef __OBJC__
// A block that calls `object`'s method (an object of a class of the program's), for code built without -fblocks.
id operator_block(id object, SEL selector);
@class Protocol;
#ifndef OPERATOR_PROTOCOL_NSObject
#define OPERATOR_PROTOCOL_NSObject
@protocol NSObject
@end
#endif
#ifndef OPERATOR_CLASS_NSObject
#define OPERATOR_CLASS_NSObject
@interface NSObject <NSObject>
+ (id)alloc;
+ (id)allocWithZone:(void *)zone;
+ (BOOL)conformsToProtocol:(Protocol *)protocol;
+ (id)new;
+ (Class)class;
+ (id)description;
+ (BOOL)instancesRespondToSelector:(SEL)selector;
- (id)init;
- (void)dealloc;
- (id)self;
- (BOOL)conformsToProtocol:(Protocol *)protocol;
- (id)copy;
- (id)mutableCopy;
- (id)retain;
- (void)release;
- (id)autorelease;
- (Class)class;
- (Class)superclass;
- (id)description;
- (id)debugDescription;
- (BOOL)isEqual:(id)object;
- (NSUInteger)hash;
- (BOOL)isKindOfClass:(Class)cls;
- (BOOL)isMemberOfClass:(Class)cls;
- (BOOL)respondsToSelector:(SEL)selector;
- (id)performSelector:(SEL)selector;
- (id)performSelector:(SEL)selector withObject:(id)object;
- (id)valueForKey:(id)key;
- (void)setValue:(id)value forKey:(id)key;
- (id)valueForKeyPath:(id)keyPath;
@end
#endif
#ifndef OPERATOR_CLASS_NSProxy
#define OPERATOR_CLASS_NSProxy
@interface NSProxy
@end
#endif
#ifndef OPERATOR_CLASS_NSConstantString
#define OPERATOR_CLASS_NSConstantString
@interface NSConstantString : NSObject
@end
#endif
#endif
