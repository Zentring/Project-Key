#import "Protocol.h"

static inline void PKProbe(void (^completion)(NSString *, NSString *, NSNumber *)) {
  NSXPCConnection *connection = [[NSXPCConnection alloc] initWithServiceName:@"org.projectkey.Updater"];
  connection.remoteObjectInterface = [NSXPCInterface interfaceWithProtocol:@protocol(PKUpdateService)];
  __block BOOL finished = NO;
  void (^finish)(NSString *, NSString *, NSNumber *) = ^(NSString *version, NSString *digest, NSNumber *size) {
    dispatch_async(dispatch_get_main_queue(), ^{
      if (finished) return;
      finished = YES;
      [connection invalidate];
      completion(version, digest, size);
    });
  };
  connection.interruptionHandler = ^{ finish(nil, nil, nil); };
  [connection resume];
  id<PKUpdateService> proxy = [connection remoteObjectProxyWithErrorHandler:^(NSError *error) {
    NSLog(@"Update service: %@", error);
    finish(nil, nil, nil);
  }];
  [proxy checkWithReply:finish];
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 60 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
    finish(nil, nil, nil);
  });
}
