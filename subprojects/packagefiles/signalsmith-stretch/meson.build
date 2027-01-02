project('signalsmith-stretch', 'cpp', version: '1.4.0', license: 'MIT')
stretch_dep = declare_dependency(
    include_directories: include_directories('include', is_system: true),
    dependencies: subproject('signalsmith-linear').get_variable('linear_dep'))
