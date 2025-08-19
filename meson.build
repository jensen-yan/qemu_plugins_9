project('qemu-plugins', 'c')

glib_dep = dependency('glib-2.0')
capstone_dep = dependency('capstone', required: false)
qemu_inc = include_directories('/nfs/home/yanyue/tools/qemu/include/qemu')
capstone_inc = include_directories('/nfs/home/yanyue/.local/include')

plugins = ['bb', 'empty', 'inline', 'insn', 'mem', 'syscall', 'tbstat', 'branchtrace', 'branchtrace_v2', 'branchtrace_v3']

foreach plugin : plugins
  # 特殊处理需要Capstone的插件
  deps = [glib_dep]
  includes = [qemu_inc]
  
  if plugin == 'branchtrace_v3'
    if capstone_dep.found()
      deps += capstone_dep
    else
      # Fallback to manual capstone linking
      deps += declare_dependency(
        link_args: ['-L/nfs/home/yanyue/.local/lib', '-lcapstone']
      )
    endif
    includes += capstone_inc
  endif
  
  shared_module(plugin,
    sources: plugin + '.c',
    include_directories: includes,
    dependencies: deps,
    name_prefix: 'lib',
    install: false
  )
endforeach

run_target('run',
  command: ['qemu-riscv64', '-plugin', './libinsn.so,match=ecall', '-d', 'plugin', '/nfs/home/yanyue/tests/riscv_tests/hello']
)
