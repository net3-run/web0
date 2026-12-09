// The places of upstream that stop the process under the single process
// mode (0202, 0204): a rule is written against the line that crashed, by its
// anchor, the way 0104 says, and not before.

import { OP_INSERT_AFTER, OP_REPLACE } from '../lib/ruleApply.js'

const FILE = 'content/browser/service_host/utility_process_host.cc'

export const rule_li = [
  {
    // The MacOS video capture code and the audio service want a thread with
    // a CFRunLoop, and take the process down without one: a CHECK in
    // `media::VideoCaptureDeviceFactoryApple::GetDevicesInfo` on the first
    // enumeration of the cameras. The service process gets such a thread by
    // `--message-loop-type-ui`; the thread made under the single process
    // mode gets its pump from here (0204).
    id: 'utility_thread_pump_include',
    file: FILE,
    op: OP_INSERT_AFTER,
    anchor: '#include "base/logging.h"\n',
    with: '#include "base/message_loop/message_pump_type.h"\n'
  },
  {
    id: 'utility_thread_ui_pump',
    file: FILE,
    op: OP_REPLACE,
    anchor: '    in_process_thread_->Start();',
    with: [
      '#if BUILDFLAG(IS_MAC)',
      '    // The MacOS video capture code and the audio service want a thread with',
      '    // a CFRunLoop: the service process gets one by `--message-loop-type-ui`,',
      '    // a thread made here gets its pump from here.',
      '    in_process_thread_->StartWithOptions(',
      '        base::Thread::Options(base::MessagePumpType::UI, 0));',
      '#else',
      '    in_process_thread_->StartWithOptions(base::Thread::Options());',
      '#endif'
    ].join('\n')
  },
  {
    // Under the single process mode the audio service lives in process, in
    // the sequence-local storage of the UI thread, and goes away only with
    // the thread controller of //content: after the BrowserMainLoop that
    // owned the SystemMonitor. The notifier of the service must not look for
    // it then (0204).
    id: 'device_notifier_without_monitor',
    file: 'services/audio/device_notifier.cc',
    op: OP_REPLACE,
    anchor: '  base::SystemMonitor::Get()->RemoveDevicesChangedObserver(this);',
    with: [
      '  // Under the single process mode the service can outlive the',
      '  // SystemMonitor.',
      '  if (auto* monitor = base::SystemMonitor::Get()) {',
      '    monitor->RemoveDevicesChangedObserver(this);',
      '  }'
    ].join('\n')
  }
]
