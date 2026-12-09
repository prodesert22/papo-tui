/* Papo TUI Notifier: posts the program's notifications in Notification Center under the name and
 * icon of Papo TUI, and tells the program when one is clicked. A terminal program cannot do this
 * itself: Notification Center reports clicks only to an application bundle.
 *
 * The program starts it and talks to it by lines; the title and text are Base64, since they come
 * from other users and may hold any character:
 *
 *   in:  post <id> <title> <text>     remove <id>
 *   out: ready | denied               click <id>
 *
 * It ends when its input closes. Started by a click after the program ended, it has nobody to
 * tell and ends too. */
#import <AppKit/AppKit.h>
#import <UserNotifications/UserNotifications.h>
#include <stdio.h>
#include <string.h>

@interface PapoNotifier : NSObject <UNUserNotificationCenterDelegate>
@property(nonatomic) BOOL allowed;
@property(nonatomic, strong) NSMutableData *pending;
@end

static void say(NSString *line)
{
    printf("%s\n", line.UTF8String);
    fflush(stdout);
}

static NSString *decoded(NSString *value)
{
    NSData *data = [[NSData alloc] initWithBase64EncodedString:value options:0];
    NSString *text =
        data ? [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] : nil;
    return text ? text : @"";
}

/* Only the digits of an id the program chose; anything else is refused. */
static BOOL valid_id(NSString *value)
{
    if (value.length == 0 || value.length > 10)
        return NO;
    NSCharacterSet *digits = [NSCharacterSet decimalDigitCharacterSet];
    return [[value stringByTrimmingCharactersInSet:digits] length] == 0;
}

@implementation PapoNotifier

- (void)command:(NSString *)line
{
    NSArray<NSString *> *fields = [line componentsSeparatedByString:@" "];
    UNUserNotificationCenter *center = [UNUserNotificationCenter currentNotificationCenter];
    if (fields.count == 4 && [fields[0] isEqualToString:@"post"] && valid_id(fields[1])) {
        if (!self.allowed)
            return;
        UNMutableNotificationContent *content = [[UNMutableNotificationContent alloc] init];
        content.title = decoded(fields[2]);
        content.body = decoded(fields[3]);
        UNNotificationRequest *request = [UNNotificationRequest requestWithIdentifier:fields[1]
                                                                              content:content
                                                                              trigger:nil];
        [center addNotificationRequest:request withCompletionHandler:nil];
    } else if (fields.count == 2 && [fields[0] isEqualToString:@"remove"] && valid_id(fields[1])) {
        [center removeDeliveredNotificationsWithIdentifiers:@[ fields[1] ]];
        [center removePendingNotificationRequestsWithIdentifiers:@[ fields[1] ]];
    }
}

- (void)input:(NSData *)data
{
    if (data.length == 0) {
        /* The program ended: its notifications go with it. */
        [[UNUserNotificationCenter currentNotificationCenter] removeAllDeliveredNotifications];
        [NSApp terminate:nil];
        return;
    }
    [self.pending appendData:data];
    for (;;) {
        const char *bytes = self.pending.bytes;
        const char *end = memchr(bytes, '\n', self.pending.length);
        if (!end)
            break;
        NSUInteger length = (NSUInteger)(end - bytes);
        NSString *line = [[NSString alloc] initWithBytes:bytes
                                                  length:length
                                                encoding:NSUTF8StringEncoding];
        [self.pending replaceBytesInRange:NSMakeRange(0, length + 1) withBytes:NULL length:0];
        if (line)
            [self command:line];
    }
    /* A line longer than any command is dropped rather than kept growing. */
    if (self.pending.length > 65536)
        self.pending.length = 0;
}

- (void)userNotificationCenter:(UNUserNotificationCenter *)center
       willPresentNotification:(UNNotification *)notification
         withCompletionHandler:(void (^)(UNNotificationPresentationOptions))completion
{
    (void)center;
    (void)notification;
    completion(UNNotificationPresentationOptionBanner | UNNotificationPresentationOptionList);
}

- (void)userNotificationCenter:(UNUserNotificationCenter *)center
    didReceiveNotificationResponse:(UNNotificationResponse *)response
             withCompletionHandler:(void (^)(void))completion
{
    (void)center;
    if ([response.actionIdentifier isEqualToString:UNNotificationDefaultActionIdentifier]) {
        NSString *identifier = response.notification.request.identifier;
        if (valid_id(identifier))
            say([@"click " stringByAppendingString:identifier]);
    }
    completion();
}

@end

int main(void)
{
    @autoreleasepool {
        NSApplication *application = [NSApplication sharedApplication];
        application.activationPolicy = NSApplicationActivationPolicyAccessory;
        PapoNotifier *notifier = [[PapoNotifier alloc] init];
        notifier.pending = [NSMutableData data];
        UNUserNotificationCenter *center = [UNUserNotificationCenter currentNotificationCenter];
        center.delegate = notifier;
        [center requestAuthorizationWithOptions:UNAuthorizationOptionAlert
                              completionHandler:^(BOOL granted, NSError *error) {
                                (void)error;
                                dispatch_async(dispatch_get_main_queue(), ^{
                                  notifier.allowed = granted;
                                  say(granted ? @"ready" : @"denied");
                                });
                              }];
        NSFileHandle *input = [NSFileHandle fileHandleWithStandardInput];
        input.readabilityHandler = ^(NSFileHandle *handle) {
          NSData *data = handle.availableData;
          dispatch_async(dispatch_get_main_queue(), ^{
            [notifier input:data];
          });
        };
        [application run];
    }
    return 0;
}
