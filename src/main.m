/* main.m -- iOS app shell: APK import, extraction, JIT check, game view,
 * touch + game controller input.
 *
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE.
 */
#import <UIKit/UIKit.h>
#import <AVFoundation/AVFoundation.h>
#import <GameController/GameController.h>
#import <QuartzCore/QuartzCore.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include <sys/stat.h>
#include <unistd.h>

#include "apk_extract.h"
#include "game.h"
#include "jit.h"
#include "log.h"

static NSString *const kHelpText =
  @"How to play:\n\n"
  @"1. Download the Android build of Sonic Triple Trouble 16-Bit (the .apk file) from its Game Jolt page.\n"
  @"2. Tap \"Choose APK\" and pick it (or put it in Files \u203a On My iPhone \u203a STT16).\n"
  @"3. Turn on JIT with StikDebug: open StikDebug, tap Connect by App / Enable JIT, pick STT16. "
  @"On iOS 26, choose the script universal.js.\n"
  @"4. Come back here. The game starts by itself.\n\n"
  @"If something goes wrong, send log.txt from Files \u203a On My iPhone \u203a STT16.";

// ---------------------------------------------------------------------------
// GL view
// ---------------------------------------------------------------------------

@interface GLView : UIView
@end

@implementation GLView {
  NSMutableArray<UITouch *> *_touches; // index = pointer id given to the game
}
+ (Class)layerClass { return [CAEAGLLayer class]; }
- (instancetype)initWithFrame:(CGRect)frame {
  if ((self = [super initWithFrame:frame])) {
    CAEAGLLayer *l = (CAEAGLLayer *)self.layer;
    l.opaque = YES;
    l.drawableProperties = @{ kEAGLDrawablePropertyRetainedBacking: @NO,
                              kEAGLDrawablePropertyColorFormat: kEAGLColorFormatRGBA8 };
    self.contentScaleFactor = UIScreen.mainScreen.nativeScale;
    self.multipleTouchEnabled = YES;
    _touches = [NSMutableArray array];
  }
  return self;
}
- (int)idFor:(UITouch *)t create:(BOOL)create {
  NSUInteger i = [_touches indexOfObjectIdenticalTo:t];
  if (i != NSNotFound) return (int)i;
  if (!create) return -1;
  NSUInteger free = [_touches indexOfObjectIdenticalTo:(id)[NSNull null]];
  if (free != NSNotFound) { _touches[free] = t; return (int)free; }
  [_touches addObject:t];
  return (int)_touches.count - 1;
}
- (void)send:(NSSet<UITouch *> *)touches action:(int)action {
  CGFloat s = self.contentScaleFactor;
  for (UITouch *t in touches) {
    int pid = [self idFor:t create:(action == 0)];
    if (pid < 0) continue;
    CGPoint p = [t locationInView:self];
    game_push_touch(action, pid, (float)(p.x * s), (float)(p.y * s));
    if (action == 1) _touches[pid] = (id)[NSNull null];
  }
}
- (void)touchesBegan:(NSSet<UITouch *> *)t withEvent:(UIEvent *)e { [self send:t action:0]; }
- (void)touchesMoved:(NSSet<UITouch *> *)t withEvent:(UIEvent *)e { [self send:t action:2]; }
- (void)touchesEnded:(NSSet<UITouch *> *)t withEvent:(UIEvent *)e { [self send:t action:1]; }
- (void)touchesCancelled:(NSSet<UITouch *> *)t withEvent:(UIEvent *)e { [self send:t action:1]; }
@end

// ---------------------------------------------------------------------------
// view controller
// ---------------------------------------------------------------------------

@interface GameViewController : UIViewController <UIDocumentPickerDelegate>
- (void)refresh;
- (void)importFileAtURL:(NSURL *)url;
@end

static GameViewController *g_vc;

static void ui_status(const char *text) {
  NSString *s = [NSString stringWithUTF8String:text];
  dispatch_async(dispatch_get_main_queue(), ^{ [g_vc performSelector:@selector(setStatus:) withObject:s]; });
}
static void ui_error(const char *title, const char *msg) {
  NSString *t = [NSString stringWithUTF8String:title], *m = [NSString stringWithUTF8String:msg];
  dispatch_async(dispatch_get_main_queue(), ^{ [g_vc performSelector:@selector(showError:message:) withObject:t withObject:m]; });
}
static void ui_started(void) {
  dispatch_async(dispatch_get_main_queue(), ^{ [g_vc performSelector:@selector(gameStarted)]; });
}
static void ui_quit(void) { log_printf("exiting after the game asked to quit"); exit(0); }

@implementation GameViewController {
  GLView *_glView;
  UIView *_overlay;
  UILabel *_title, *_status;
  UIButton *_chooseButton, *_jitButton, *_helpButton;
  UIProgressView *_progress;
  CADisplayLink *_link;
  NSTimer *_jitTimer;
  BOOL _extracting, _started, _jitAlertShown;
  jit_status _jit;
  NSString *_apkPath, *_gameDir, *_saveDir, *_docs;
}

- (void)loadView {
  _glView = [[GLView alloc] initWithFrame:UIScreen.mainScreen.bounds];
  _glView.backgroundColor = UIColor.blackColor;
  self.view = _glView;
}

- (UIButton *)button:(NSString *)title action:(SEL)sel {
  UIButtonConfiguration *c = [UIButtonConfiguration filledButtonConfiguration];
  c.title = title;
  c.cornerStyle = UIButtonConfigurationCornerStyleLarge;
  c.contentInsets = NSDirectionalEdgeInsetsMake(10, 20, 10, 20);
  UIButton *b = [UIButton buttonWithConfiguration:c primaryAction:nil];
  [b addTarget:self action:sel forControlEvents:UIControlEventTouchUpInside];
  return b;
}

- (void)viewDidLoad {
  [super viewDidLoad];
  g_vc = self;
  NSFileManager *fm = NSFileManager.defaultManager;
  _docs = [fm URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject.path;
  NSString *support = [fm URLsForDirectory:NSApplicationSupportDirectory inDomains:NSUserDomainMask].firstObject.path;
  _gameDir = [support stringByAppendingPathComponent:@"game"];
  _saveDir = [_docs stringByAppendingPathComponent:@"save"];
  [fm createDirectoryAtPath:_gameDir withIntermediateDirectories:YES attributes:nil error:nil];
  [fm createDirectoryAtPath:_saveDir withIntermediateDirectories:YES attributes:nil error:nil];

  _overlay = [[UIView alloc] init];
  _overlay.backgroundColor = [UIColor colorWithWhite:0.05 alpha:1];
  _overlay.translatesAutoresizingMaskIntoConstraints = NO;
  [self.view addSubview:_overlay];

  _title = [[UILabel alloc] init];
  _title.text = @"Sonic Triple Trouble 16-Bit \u2014 iOS loader (experimental)";
  _title.textColor = UIColor.whiteColor;
  _title.font = [UIFont boldSystemFontOfSize:22];
  _title.textAlignment = NSTextAlignmentCenter;
  _title.numberOfLines = 0;

  _status = [[UILabel alloc] init];
  _status.textColor = [UIColor colorWithWhite:0.85 alpha:1];
  _status.font = [UIFont systemFontOfSize:17];
  _status.textAlignment = NSTextAlignmentCenter;
  _status.numberOfLines = 0;

  _progress = [[UIProgressView alloc] initWithProgressViewStyle:UIProgressViewStyleDefault];
  _progress.hidden = YES;

  _chooseButton = [self button:@"Choose APK" action:@selector(chooseAPK)];
  _jitButton = [self button:@"Open StikDebug" action:@selector(openStikDebug)];
  _helpButton = [self button:@"Help" action:@selector(showHelp)];
  UIStackView *buttons = [[UIStackView alloc] initWithArrangedSubviews:@[ _chooseButton, _jitButton, _helpButton ]];
  buttons.axis = UILayoutConstraintAxisHorizontal;
  buttons.spacing = 16;

  UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:@[ _title, _status, _progress, buttons ]];
  stack.axis = UILayoutConstraintAxisVertical;
  stack.alignment = UIStackViewAlignmentCenter;
  stack.spacing = 18;
  stack.translatesAutoresizingMaskIntoConstraints = NO;
  [_overlay addSubview:stack];

  [NSLayoutConstraint activateConstraints:@[
    [_overlay.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor],
    [_overlay.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor],
    [_overlay.topAnchor constraintEqualToAnchor:self.view.topAnchor],
    [_overlay.bottomAnchor constraintEqualToAnchor:self.view.bottomAnchor],
    [stack.centerXAnchor constraintEqualToAnchor:_overlay.centerXAnchor],
    [stack.centerYAnchor constraintEqualToAnchor:_overlay.centerYAnchor],
    [stack.widthAnchor constraintLessThanOrEqualToAnchor:_overlay.widthAnchor multiplier:0.9],
    [_progress.widthAnchor constraintEqualToConstant:320],
  ]];

  [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(controllerChanged:)
                                             name:GCControllerDidConnectNotification object:nil];
  [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(controllerChanged:)
                                             name:GCControllerDidDisconnectNotification object:nil];
}

- (BOOL)prefersStatusBarHidden { return YES; }
- (BOOL)prefersHomeIndicatorAutoHidden { return YES; }
- (UIRectEdge)preferredScreenEdgesDeferringSystemGestures { return UIRectEdgeAll; }
- (UIInterfaceOrientationMask)supportedInterfaceOrientations { return UIInterfaceOrientationMaskLandscape; }

- (void)viewDidAppear:(BOOL)animated {
  [super viewDidAppear:animated];
  [self refresh];
}

- (void)setStatus:(NSString *)s { _status.text = s; }

- (void)showError:(NSString *)title message:(NSString *)msg {
  NSString *full = [NSString stringWithFormat:@"%@\n\nlog.txt is in Files \u203a On My iPhone \u203a STT16. "
                                              @"Send it to whoever is helping you.", msg];
  _overlay.hidden = NO;
  _status.text = [NSString stringWithFormat:@"%@: %@", title, msg];
  UIAlertController *a = [UIAlertController alertControllerWithTitle:title message:full
                                                      preferredStyle:UIAlertControllerStyleAlert];
  [a addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleDefault handler:nil]];
  [self presentViewController:a animated:YES completion:nil];
}

- (void)showHelp {
  UIAlertController *a = [UIAlertController alertControllerWithTitle:@"Help" message:kHelpText
                                                      preferredStyle:UIAlertControllerStyleAlert];
  [a addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleDefault handler:nil]];
  [self presentViewController:a animated:YES completion:nil];
}

// --- step 1: APK ---------------------------------------------------------------

- (void)refresh {
  if (_started || _extracting) return;
  char apk[1200];
  if (!apk_find(_docs.UTF8String, apk, sizeof(apk))) {
    _status.text = @"No game file yet.\nTap \"Choose APK\" and pick the Sonic Triple Trouble 16-Bit .apk you "
                   @"downloaded from Game Jolt.";
    [_chooseButton setTitle:@"Choose APK" forState:UIControlStateNormal];
    _chooseButton.hidden = NO;
    _jitButton.hidden = YES;
    return;
  }
  _apkPath = [NSString stringWithUTF8String:apk];
  log_printf("APK: %s", apk);
  if (!apk_is_extracted(apk, _gameDir.UTF8String)) { [self extract]; return; }
  [self checkJIT];
}

- (void)extract {
  _extracting = YES;
  _status.text = @"Unpacking the game from the APK\u2026 (only the first time)";
  _progress.hidden = NO;
  _progress.progress = 0;
  _chooseButton.hidden = YES;
  NSString *apk = _apkPath, *dir = _gameDir;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    char err[512] = "";
    log_step("extracting %s", apk.lastPathComponent.UTF8String);
    int rc = apk_extract(apk.UTF8String, dir.UTF8String, progress_cb, (__bridge void *)self, err, sizeof(err));
    NSString *e = [NSString stringWithUTF8String:err];
    dispatch_async(dispatch_get_main_queue(), ^{
      self->_extracting = NO;
      self->_progress.hidden = YES;
      if (rc != 0) {
        self->_chooseButton.hidden = NO;
        [self showError:@"Could not unpack the APK" message:e];
        return;
      }
      [self checkJIT];
    });
  });
}

static void progress_cb(void *ctx, int done, int total) {
  GameViewController *vc = (__bridge GameViewController *)ctx;
  float f = total ? (float)done / (float)total : 0;
  dispatch_async(dispatch_get_main_queue(), ^{ vc->_progress.progress = f; });
}

- (void)chooseAPK {
  UTType *apk = [UTType typeWithFilenameExtension:@"apk"];
  NSArray<UTType *> *types = apk ? @[ apk, UTTypeData ] : @[ UTTypeData ];
  UIDocumentPickerViewController *p = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:types asCopy:YES];
  p.delegate = self;
  [self presentViewController:p animated:YES completion:nil];
}

- (void)documentPicker:(UIDocumentPickerViewController *)c didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls {
  if (urls.firstObject) [self importFileAtURL:urls.firstObject];
}

- (void)importFileAtURL:(NSURL *)url {
  if (![url.pathExtension.lowercaseString isEqualToString:@"apk"]) {
    [self showError:@"That is not an APK" message:@"Please pick the .apk file of Sonic Triple Trouble 16-Bit."];
    return;
  }
  BOOL scoped = [url startAccessingSecurityScopedResource];
  NSString *dest = [_docs stringByAppendingPathComponent:@"game.apk"];
  NSFileManager *fm = NSFileManager.defaultManager;
  NSError *err = nil;
  if (![url.path isEqualToString:dest]) {
    [fm removeItemAtPath:dest error:nil];
    [fm copyItemAtURL:url toURL:[NSURL fileURLWithPath:dest] error:&err];
  }
  if (scoped) [url stopAccessingSecurityScopedResource];
  if (err) { [self showError:@"Could not copy the APK" message:err.localizedDescription]; return; }
  // keep only one APK around so the newest-file rule cannot pick an old one
  for (NSString *f in [fm contentsOfDirectoryAtPath:_docs error:nil])
    if ([f.pathExtension.lowercaseString isEqualToString:@"apk"] && ![f isEqualToString:@"game.apk"])
      [fm removeItemAtPath:[_docs stringByAppendingPathComponent:f] error:nil];
  log_printf("imported APK from %s", url.lastPathComponent.UTF8String);
  [self refresh];
}

// --- step 2: JIT -----------------------------------------------------------------

- (NSString *)jitOverride {
  NSString *p = [_docs stringByAppendingPathComponent:@"jit_mode.txt"];
  NSString *s = [NSString stringWithContentsOfFile:p encoding:NSUTF8StringEncoding error:nil];
  s = [s stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet].lowercaseString;
  return s.length ? s : @"auto";
}

- (BOOL)needsScript { return _jit.txm == 1 || (_jit.txm == -1 && _jit.ios_major >= 26); }

- (void)checkJIT {
  if (_started) return;
  jit_query(&_jit);
  char why[512];
  jit_mode mode = jit_choose(&_jit, [self jitOverride].UTF8String, why, sizeof(why));
  if (mode == JIT_NONE) {
    _status.text = [NSString stringWithFormat:@"Game files are ready. Waiting for JIT\u2026\n%s", why];
    _jitButton.hidden = NO;
    // keep Choose APK reachable so a wrong or broken APK can be replaced without reinstalling
    [_chooseButton setTitle:@"Choose another APK" forState:UIControlStateNormal];
    _chooseButton.hidden = NO;
    if (!_jitTimer)
      _jitTimer = [NSTimer scheduledTimerWithTimeInterval:1.0 target:self selector:@selector(pollJIT) userInfo:nil repeats:YES];
    if (!_jitAlertShown) { _jitAlertShown = YES; [self showJITAlert:[NSString stringWithUTF8String:why]]; }
    return;
  }
  [_jitTimer invalidate];
  _jitTimer = nil;
  if (self.presentedViewController) [self dismissViewControllerAnimated:YES completion:nil];
  log_printf("JIT mode: %s", jit_mode_name(mode));
  [self startGame:mode];
}

- (void)pollJIT {
  jit_status st;
  jit_query(&st);
  if (st.cs_debugged) [self checkJIT];
}

- (void)showJITAlert:(NSString *)why {
  NSString *msg;
  if (_jit.get_task_allow == 0) {
    msg = @"This copy of the app was installed without the \"get-task-allow\" permission, so JIT can't be "
          @"turned on. Reinstall STT16 with SideStore (it adds the permission for you).";
  } else {
    msg = [NSString stringWithFormat:
      @"This app needs JIT to run the game.\n\n"
      @"1. Make sure SideStore's VPN (LocalDevVPN) is on.\n"
      @"2. Open StikDebug and enable JIT for STT16.\n"
      @"%@"
      @"3. Come back here \u2014 the game starts by itself.\n\n(%@)",
      [self needsScript] ? @"   On iOS 26: when StikDebug asks for a script, pick universal.js.\n" : @"", why];
  }
  UIAlertController *a = [UIAlertController alertControllerWithTitle:@"JIT is off" message:msg
                                                      preferredStyle:UIAlertControllerStyleAlert];
  [a addAction:[UIAlertAction actionWithTitle:@"Open StikDebug" style:UIAlertActionStyleDefault
                                      handler:^(UIAlertAction *x) { [self openStikDebug]; }]];
  [a addAction:[UIAlertAction actionWithTitle:@"Check Again" style:UIAlertActionStyleDefault
                                      handler:^(UIAlertAction *x) { self->_jitAlertShown = NO; [self checkJIT]; }]];
  [a addAction:[UIAlertAction actionWithTitle:@"Help" style:UIAlertActionStyleCancel
                                      handler:^(UIAlertAction *x) { [self showHelp]; }]];
  [self presentViewController:a animated:YES completion:nil];
}

- (void)openStikDebug {
  char url[512];
  jit_query(&_jit);
  jit_stikdebug_url(url, sizeof(url), NSBundle.mainBundle.bundleIdentifier.UTF8String, [self needsScript]);
  NSURL *u = [NSURL URLWithString:[NSString stringWithUTF8String:url]];
  log_printf("opening %s", url);
  [UIApplication.sharedApplication openURL:u options:@{} completionHandler:^(BOOL ok) {
    if (!ok) [self showError:@"StikDebug not found"
                     message:@"Install StikDebug first (see the guide), then try again."];
  }];
}

// --- step 3: run -------------------------------------------------------------------

- (void)startGame:(jit_mode)mode {
  _started = YES;
  _chooseButton.hidden = _jitButton.hidden = YES;
  _status.text = @"Starting\u2026";
  [AVAudioSession.sharedInstance setCategory:AVAudioSessionCategoryPlayback error:nil];
  [AVAudioSession.sharedInstance setActive:YES error:nil];
  UIApplication.sharedApplication.idleTimerDisabled = YES;

  GameConfig cfg;
  memset(&cfg, 0, sizeof(cfg));
  cfg.layer = (__bridge void *)_glView.layer;
  snprintf(cfg.game_dir, sizeof(cfg.game_dir), "%s", _gameDir.UTF8String);
  snprintf(cfg.save_dir, sizeof(cfg.save_dir), "%s", _saveDir.UTF8String);
  snprintf(cfg.apk_path, sizeof(cfg.apk_path), "%s", _apkPath.UTF8String);
  snprintf(cfg.device_name, sizeof(cfg.device_name), "%s", _jit.machine);
  cfg.jit = mode;
  cfg.on_status = ui_status;
  cfg.on_error = ui_error;
  cfg.on_started = ui_started;
  cfg.on_quit = ui_quit;

  _link = [CADisplayLink displayLinkWithTarget:self selector:@selector(tick)];
  if (@available(iOS 15.0, *)) _link.preferredFrameRateRange = CAFrameRateRangeMake(60, 60, 60);
  else _link.preferredFramesPerSecond = 60;
  [_link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
  game_start(&cfg);
}

- (void)gameStarted { _overlay.hidden = YES; }

- (void)tick {
  [self pollController];
  game_signal_frame();
}

- (void)controllerChanged:(NSNotification *)n {
  log_printf("game controller %s: %s", [n.name isEqualToString:GCControllerDidConnectNotification] ? "connected" : "disconnected",
             ((GCController *)n.object).vendorName.UTF8String ?: "?");
}

- (void)pollController {
  GamepadState s;
  memset(&s, 0, sizeof(s));
  GCExtendedGamepad *g = GCController.controllers.firstObject.extendedGamepad;
  if (g) {
    s.connected = 1;
    uint32_t b = 0;
    if (g.buttonA.pressed) b |= PAD_A;
    if (g.buttonB.pressed) b |= PAD_B;
    if (g.buttonX.pressed) b |= PAD_X;
    if (g.buttonY.pressed) b |= PAD_Y;
    if (g.leftShoulder.pressed) b |= PAD_L1;
    if (g.rightShoulder.pressed) b |= PAD_R1;
    if (g.leftTrigger.pressed) b |= PAD_L2;
    if (g.rightTrigger.pressed) b |= PAD_R2;
    if (g.buttonMenu.pressed) b |= PAD_START;
    if (g.buttonOptions.pressed) b |= PAD_SELECT;
    if (g.leftThumbstickButton.pressed) b |= PAD_L3;
    if (g.rightThumbstickButton.pressed) b |= PAD_R3;
    if (g.dpad.up.pressed) b |= PAD_UP;
    if (g.dpad.down.pressed) b |= PAD_DOWN;
    if (g.dpad.left.pressed) b |= PAD_LEFT;
    if (g.dpad.right.pressed) b |= PAD_RIGHT;
    s.buttons = b;
    s.lx = g.leftThumbstick.xAxis.value;
    s.ly = -g.leftThumbstick.yAxis.value; // GameController: up is +1; Android: down is +1
    s.rx = g.rightThumbstick.xAxis.value;
    s.ry = -g.rightThumbstick.yAxis.value;
  }
  game_set_gamepad(&s);
}

- (void)appPaused:(BOOL)paused {
  if (_started) game_set_paused(paused);
  if (!paused && !_started) [self refresh];
}
@end

// ---------------------------------------------------------------------------
// scene + app delegate
// ---------------------------------------------------------------------------

@interface SceneDelegate : UIResponder <UIWindowSceneDelegate>
@property (strong, nonatomic) UIWindow *window;
@end

@implementation SceneDelegate
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)opts {
  UIWindowScene *ws = (UIWindowScene *)scene;
  self.window = [[UIWindow alloc] initWithWindowScene:ws];
  GameViewController *vc = [[GameViewController alloc] init];
  self.window.rootViewController = vc;
  [self.window makeKeyAndVisible];
  for (UIOpenURLContext *c in opts.URLContexts) [vc importFileAtURL:c.URL];
}
- (void)scene:(UIScene *)scene openURLContexts:(NSSet<UIOpenURLContext *> *)contexts {
  for (UIOpenURLContext *c in contexts) [g_vc importFileAtURL:c.URL];
}
- (void)sceneWillResignActive:(UIScene *)scene { [g_vc appPaused:YES]; }
- (void)sceneDidBecomeActive:(UIScene *)scene { [g_vc appPaused:NO]; }
@end

@interface AppDelegate : UIResponder <UIApplicationDelegate>
@end

static void objc_exception_logger(NSException *e) {
  log_printf("Objective-C exception: %s: %s", e.name.UTF8String, e.reason.UTF8String ?: "");
}

@implementation AppDelegate
- (BOOL)application:(UIApplication *)app didFinishLaunchingWithOptions:(NSDictionary *)opts {
  NSString *docs = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject.path;
  log_init(docs.UTF8String);
  crash_install_handlers();
  NSSetUncaughtExceptionHandler(objc_exception_logger);
  NSString *ver = [NSBundle.mainBundle objectForInfoDictionaryKey:@"CFBundleShortVersionString"];
  log_step("app launched (version %s, %s)", ver.UTF8String ?: "?", NSBundle.mainBundle.bundleIdentifier.UTF8String ?: "?");
  return YES;
}
- (UISceneConfiguration *)application:(UIApplication *)app configurationForConnectingSceneSession:(UISceneSession *)s
                              options:(UISceneConnectionOptions *)o {
  UISceneConfiguration *c = [[UISceneConfiguration alloc] initWithName:@"Default" sessionRole:s.role];
  c.delegateClass = [SceneDelegate class];
  return c;
}
@end

int main(int argc, char *argv[]) {
  @autoreleasepool {
    return UIApplicationMain(argc, argv, nil, NSStringFromClass([AppDelegate class]));
  }
}
