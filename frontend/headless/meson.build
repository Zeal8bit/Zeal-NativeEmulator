headless_sources = files(
    'console.c',
    'response.c',
    'console_debug.c',
    'console_keys.c',
    'console_screenshot.c',
    'frontend.c',
    'main.c',
)

embed_document = [import('python').find_installation(), files('../../tools/file_to_string.py'), '@INPUT@']

headless_sources += custom_target('headless-skill',
    input: 'SKILL.md',
    output: 'skill.inc',
    command: embed_document,
    capture: true,
)

headless_sources += custom_target('headless-mcp-guide',
    input: '../../tools/zeal-mcp/README.md',
    output: 'mcp.inc',
    command: embed_document,
    capture: true,
)
