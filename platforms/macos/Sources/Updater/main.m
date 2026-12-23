#import <Sparkle/Sparkle.h>
#import "Protocol.h"

@interface UpdateService : NSObject <NSXPCListenerDelegate, PKUpdateService, SPUUpdaterDelegate>
@end

@implementation UpdateService {
  SPUStandardUpdaterController *_controller;
  NSMutableArray *_pending;
}

- (BOOL)listener:(NSXPCListener *)listener shouldAcceptNewConnection:(NSXPCConnection *)connection {
  connection.exportedInterface = [NSXPCInterface interfaceWithProtocol:@protocol(PKUpdateService)];
  connection.exportedObject = self;
  [connection resume];
  return YES;
}

- (void)checkWithReply:(void (^)(NSString *, NSString *, NSNumber *))reply {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (!self->_pending) self->_pending = [NSMutableArray array];
    [self->_pending addObject:[reply copy]];
    if (self->_pending.count > 1) return;
    if (!self->_controller) {
      self->_controller = [[SPUStandardUpdaterController alloc] initWithStartingUpdater:NO updaterDelegate:self userDriverDelegate:nil];
      NSError *error = nil;
      if (![self->_controller.updater startUpdater:&error]) {
        NSLog(@"Update service: %@", error);
        self->_controller = nil;
        [self finish:nil digest:nil size:nil];
        return;
      }
    }
    [self->_controller.updater checkForUpdateInformation];
  });
}

- (void)finish:(NSString *)version digest:(NSString *)digest size:(NSNumber *)size {
  NSArray *callbacks = _pending;
  _pending = nil;
  for (void (^reply)(NSString *, NSString *, NSNumber *) in callbacks) reply(version, digest, size);
}

- (void)updater:(SPUUpdater *)updater didFindValidUpdate:(SUAppcastItem *)item {
  NSString *version = item.displayVersionString;
  NSString *digest = item.propertiesDictionary[@"enclosure"][@"sha256"];
  NSString *url = [NSString stringWithFormat:@"https://github.com/KoukeNeko/Project-Key/releases/download/v%@/ProjectKey-%@-macos.pkg", version, version];
  if ([version isEqual:item.versionString] && [item.fileURL.absoluteString isEqual:url] &&
      [digest isKindOfClass:NSString.class] && item.contentLength > 0 &&
      [version rangeOfString:@"^[0-9]+[.][0-9]+[.][0-9]+$" options:NSRegularExpressionSearch].location == 0 &&
      [digest rangeOfString:@"^[a-f0-9]{64}$" options:NSRegularExpressionSearch].location == 0) {
    [self finish:version digest:digest size:@(item.contentLength)];
  } else {
    [self finish:nil digest:nil size:nil];
  }
}

- (void)updaterDidNotFindUpdate:(SPUUpdater *)updater {
  [self finish:@"" digest:nil size:nil];
}

- (void)updater:(SPUUpdater *)updater didFinishUpdateCycleForUpdateCheck:(SPUUpdateCheck)check error:(NSError *)error {
  if (_pending) {
    if (error) NSLog(@"Update check: %@", error);
    [self finish:nil digest:nil size:nil];
  }
}
@end

int main(void) {
  @autoreleasepool {
    UpdateService *service = [UpdateService new];
    NSXPCListener *listener = NSXPCListener.serviceListener;
    listener.delegate = service;
    [listener resume];
  }
  return 0;
}
