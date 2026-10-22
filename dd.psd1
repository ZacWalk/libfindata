@{
    schema = 1
    project = @{
        name = 'libfindata'
        type = 'library'
        'default-target' = 'findata-cli'
    }
    dependencies = @{ owner = 'application' }
    build = @{
        'x64-windows' = @{ debug = 'windows-debug'; release = 'windows-release' }
        'x64-linux' = @{ debug = 'linux-debug'; release = 'linux-release' }
    }
    targets = @(
        @{
            id = 'findata'
            kind = 'library'
            'cmake-target' = 'findata'
            'test-label' = 'findata'
            'debug-path' = 'build/{platform}/debug/{libprefix}findata{lib}'
            'release-path' = 'build/{platform}/release/{libprefix}findata{lib}'
        },
        @{
            id = 'findata-cli'
            kind = 'cli'
            'cmake-target' = 'findata_cli'
            'test-label' = 'findata'
            'debug-path' = 'build/{platform}/debug/findata{exe}'
            'release-path' = 'build/{platform}/release/findata{exe}'
        }
    )
    commands = @{
        asan = @{
            description = 'Run offline acquisition tests with ASan (and fatal UBSan on GCC).'
            script = 'scripts/asan.ps1'
            effects = 'write'
            'supports-dry-run' = $true
            'timeout-secs' = 7200
            parameters = @{}
        }
    }
}
