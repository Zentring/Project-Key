#import "Client.h"

int main(int argc, const char **argv) {
  @autoreleasepool {
    if (argc != 3) return 2;
    NSString *expected = @(argv[1]);
    NSString *hash = @(argv[2]);
    PKProbe(^(NSString *version, NSString *digest, NSNumber *size) {
      if ([expected isEqual:@"reject"]) exit(version == nil ? 0 : 1);
      if (![version isEqual:expected]) exit(1);
      if (version.length && (![digest isEqual:hash] || size.integerValue != 5)) exit(1);
      exit(0);
    });
    [NSRunLoop.mainRunLoop run];
    return 2;
  }
}
