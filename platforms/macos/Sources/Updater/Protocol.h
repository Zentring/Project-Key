#import <Foundation/Foundation.h>

// No caller-supplied URL, file path, headers or input data crosses this boundary.
@protocol PKUpdateService
- (void)checkWithReply:(void (^)(NSString *version, NSString *digest, NSNumber *size))reply;
@end
