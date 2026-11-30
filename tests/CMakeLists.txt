# Retained repositories share this test-only library so storage-backed suites
# compile the same implementations without duplicating their source lists.
set(CMAKE_AUTORCC ON)
add_library(SomethingQtTestRepositories STATIC
    ../src/storage/repositories.cpp
    ../src/storage/desktop_applications_repository.cpp
    ../src/storage/setups_repository.cpp
    ../src/storage/wallpapers_repository.cpp
    ../src/storage/preferences_repository.cpp
    ../src/storage/weather_repository.cpp
    ../src/storage/weather_comparison_repository.cpp
    ../src/storage/favorites_repository.cpp
    ../src/storage/favorite_news_repository.cpp
    ../src/storage/task_repository.cpp
    ../src/storage/task_automation_repository.cpp
    ../src/storage/scheduling_repository.cpp
    ../src/storage/task_history_repository.cpp
    ../src/storage/steam_game_catalog_repository.cpp
    ../src/storage/steam_price_repository.cpp
    ../src/storage/steam_release_repository.cpp
    ../src/storage/steam_game_updates_repository.cpp
    ../src/storage/currency_favorites_repository.cpp
    ../src/storage/universal_search_repository.cpp
    ../src/storage/steam_collections_repository.cpp
    ../src/storage/automation_repository.cpp
    ../src/storage/application_usage_repository.cpp
    ../src/domain/automation_rules.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_rules.cpp
    ../src/domain/task_scheduling.cpp
    ../src/domain/steam_game.cpp
    ../src/domain/steam_game_catalog.cpp
    ../src/domain/steam_release.cpp
    ../src/domain/steam_game_updates.cpp
    ../src/domain/steam_collections.cpp
    ../src/domain/weather_currency.cpp
    ../src/domain/universal_search.cpp
)
target_link_libraries(SomethingQtTestRepositories PUBLIC Qt6::Core Qt6::Sql)

add_executable(SomethingQtAutomationRulesTests
    automation_rules_test.cpp
    ../src/domain/automation_rules.cpp
)
target_include_directories(SomethingQtAutomationRulesTests PRIVATE ../src)
target_link_libraries(SomethingQtAutomationRulesTests PRIVATE Qt6::Core Qt6::Test)
add_test(NAME SomethingQtAutomationRulesTests COMMAND SomethingQtAutomationRulesTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/automation-rules-results.txt,txt")

add_executable(SomethingQtApplicationCommandTests
    application_command_test.cpp
    ../src/controllers/background_controller.cpp
    ../src/platform/windows_startup.cpp
    ../src/controllers/tasks_controller.cpp
    ../src/controllers/task_draft.cpp
    ../src/controllers/tasks_list.cpp
    ../src/controllers/tasks_editor.cpp
    ../src/controllers/terminal_controller.cpp
    ../src/controllers/terminal_transcript.cpp
    ../src/models/tasks_model.cpp
    ../src/models/terminal_output_model.cpp
    ../src/application/application_lifecycle.cpp
    ../src/application/application_service_graph.cpp
    ../src/application/capability_registry.cpp
    ../src/application/command_parser.cpp
    ../src/application/command_completion.cpp
    ../src/application/command_registry.cpp
    ../src/application/operation_coordinator.cpp
    ../src/domain/app_error.cpp
    ../src/domain/task_date_rules.cpp
    ../src/domain/task_rules.cpp
    ../src/platform/profile_instance_lock.cpp
    ../src/providers/network_worker.cpp
    ../src/providers/provider_policy.cpp
    ../src/providers/provider_response_cache.cpp
    ../src/services/application_command_service.cpp
    ../src/services/console_builtins.cpp
    ../src/services/console_feature_commands.cpp
    ../src/services/application_mutation_workflow.cpp
    ../src/services/preferences_service.cpp
    ../src/services/bounded_worker_pool.cpp
    ../src/services/task_service.cpp
    ../src/services/task_automation_service.cpp
    ../src/services/wallpaper_service.cpp
    ../src/services/wallpaper_asset_store.cpp
    ../src/services/favorites_service.cpp
    ../src/services/desktop_applications_service.cpp
    ../src/services/setups_service.cpp
    ../src/services/setup_icon_store.cpp
    ../src/domain/favorite_rules.cpp
    ../src/domain/desktop_application_rules.cpp
    ../src/providers/provider_parsers.cpp
    ../src/providers/telegram_parser.cpp
    ../src/providers/youtube_parser.cpp
    ../src/application/route_catalog.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_scheduling.cpp
    ../src/storage/schema_migrator.cpp
    ../src/storage/storage_worker.cpp
)
target_include_directories(SomethingQtApplicationCommandTests PRIVATE ../src)
target_link_libraries(SomethingQtApplicationCommandTests PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Sql Qt6::Test lexbor_static)
add_test(NAME SomethingQtApplicationCommandTests COMMAND SomethingQtApplicationCommandTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/application-command-results.txt,txt")

add_executable(SomethingQtTerminalOutputTests
    terminal_output_model_test.cpp
    ../src/models/terminal_output_model.cpp
)
target_include_directories(SomethingQtTerminalOutputTests PRIVATE ../src)
target_link_libraries(SomethingQtTerminalOutputTests PRIVATE Qt6::Core Qt6::Test)
add_test(NAME SomethingQtTerminalOutputTests COMMAND SomethingQtTerminalOutputTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/terminal-output-results.txt,txt")

add_executable(SomethingQtBackgroundControllerTests
    background_controller_test.cpp
    ../src/controllers/background_controller.cpp
    ../src/platform/windows_startup.cpp
)
target_include_directories(SomethingQtBackgroundControllerTests PRIVATE ../src)
target_link_libraries(SomethingQtBackgroundControllerTests PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test)
add_test(NAME SomethingQtBackgroundControllerTests COMMAND SomethingQtBackgroundControllerTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/background-controller-results.txt,txt")
set_tests_properties(SomethingQtBackgroundControllerTests PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(SomethingQtConsolePhaseThreeTests
    console_phase_three_test.cpp
    ../src/application/application_lifecycle.cpp
    ../src/application/application_service_graph.cpp
    ../src/application/capability_registry.cpp
    ../src/application/command_parser.cpp
    ../src/application/command_completion.cpp
    ../src/application/command_registry.cpp
    ../src/application/operation_coordinator.cpp
    ../src/application/route_catalog.cpp
    ../src/domain/app_error.cpp
    ../src/domain/desktop_application_rules.cpp
    ../src/domain/favorite_rules.cpp
    ../src/domain/task_date_rules.cpp
    ../src/domain/task_rules.cpp
    ../src/platform/profile_instance_lock.cpp
    ../src/providers/network_worker.cpp
    ../src/providers/provider_policy.cpp
    ../src/providers/provider_response_cache.cpp
    ../src/providers/provider_parsers.cpp
    ../src/providers/telegram_parser.cpp
    ../src/providers/youtube_parser.cpp
    ../src/services/application_command_service.cpp
    ../src/services/console_builtins.cpp
    ../src/services/console_feature_commands.cpp
    ../src/services/application_mutation_workflow.cpp
    ../src/services/preferences_service.cpp
    ../src/services/bounded_worker_pool.cpp
    ../src/services/task_service.cpp
    ../src/services/wallpaper_service.cpp
    ../src/services/wallpaper_asset_store.cpp
    ../src/services/favorites_service.cpp
    ../src/services/desktop_applications_service.cpp
    ../src/services/setups_service.cpp
    ../src/services/setup_icon_store.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_scheduling.cpp
    ../src/storage/schema_migrator.cpp
    ../src/storage/storage_worker.cpp
)
target_include_directories(SomethingQtConsolePhaseThreeTests PRIVATE ../src)
target_link_libraries(SomethingQtConsolePhaseThreeTests PRIVATE
    Qt6::Core Qt6::Gui Qt6::Network Qt6::Sql Qt6::Test lexbor_static)
add_test(NAME SomethingQtConsolePhaseThreeTests COMMAND SomethingQtConsolePhaseThreeTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/console-phase-three-results.txt,txt")
set_tests_properties(SomethingQtApplicationCommandTests SomethingQtTerminalOutputTests
    SomethingQtConsolePhaseThreeTests PROPERTIES TIMEOUT 60)

add_executable(SomethingQtLifecycleTests
    lifecycle_error_test.cpp
    ../src/controllers/file_explorer_controller.cpp
    ../src/models/file_explorer_model.cpp
    ../src/application/application_lifecycle.cpp
    ../src/application/application_service_graph.cpp
    ../src/application/capability_registry.cpp
    ../src/application/operation_coordinator.cpp
    ../src/domain/app_error.cpp
    ../src/domain/task_rules.cpp
    ../src/platform/profile_instance_lock.cpp
    ../src/providers/network_worker.cpp
    ../src/providers/provider_policy.cpp
    ../src/providers/provider_response_cache.cpp
    ../src/services/bounded_worker_pool.cpp
    ../src/services/file_explorer_service.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_scheduling.cpp
    ../src/storage/schema_migrator.cpp
    ../src/storage/storage_worker.cpp
)

target_include_directories(SomethingQtLifecycleTests PRIVATE
    ../src
)

target_link_libraries(SomethingQtLifecycleTests PRIVATE
    Qt6::Core
    Qt6::Network
    Qt6::Sql
    Qt6::Test
)

add_test(NAME SomethingQtLifecycleTests COMMAND SomethingQtLifecycleTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtLifecycleTests-results.txt,txt")

add_executable(SomethingQtStorageTests
    storage_repository_test.cpp
    ../src/domain/app_error.cpp
    ../src/domain/task_rules.cpp
    ../src/services/preferences_service.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_scheduling.cpp
    ../src/storage/schema_migrator.cpp
)

target_include_directories(SomethingQtStorageTests PRIVATE
    ../src
)

target_link_libraries(SomethingQtStorageTests PRIVATE
    Qt6::Core
    Qt6::Sql
    Qt6::Test
)

add_test(NAME SomethingQtStorageTests COMMAND SomethingQtStorageTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtStorageTests-results.txt,txt")

add_executable(SomethingQtTaskHistoryTests
    task_history_test.cpp
    ../src/domain/app_error.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_rules.cpp
    ../src/domain/task_scheduling.cpp
    ../src/storage/schema_migrator.cpp
)
target_include_directories(SomethingQtTaskHistoryTests PRIVATE ../src)
target_link_libraries(SomethingQtTaskHistoryTests PRIVATE
    Qt6::Core Qt6::Sql Qt6::Test)
add_test(NAME SomethingQtTaskHistoryTests COMMAND SomethingQtTaskHistoryTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtTaskHistoryTests-results.txt,txt")
set_tests_properties(SomethingQtTaskHistoryTests PROPERTIES TIMEOUT 60)

add_executable(SomethingQtTaskDomainTests
    task_domain_test.cpp
    ../src/domain/app_error.cpp
    ../src/domain/task_rules.cpp
)
target_include_directories(SomethingQtTaskDomainTests PRIVATE ../src)
target_link_libraries(SomethingQtTaskDomainTests PRIVATE Qt6::Core Qt6::Test)
add_test(NAME SomethingQtTaskDomainTests COMMAND SomethingQtTaskDomainTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtTaskDomainTests-results.txt,txt")

add_executable(SomethingQtSchedulingTests
    scheduling_test.cpp
    ../src/domain/app_error.cpp
    ../src/domain/scheduling_engine.cpp
    ../src/domain/task_scheduling.cpp
)
target_include_directories(SomethingQtSchedulingTests PRIVATE ../src)
target_link_libraries(SomethingQtSchedulingTests PRIVATE Qt6::Core Qt6::Test)
add_test(NAME SomethingQtSchedulingTests COMMAND SomethingQtSchedulingTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtSchedulingTests-results.txt,txt")

add_executable(SomethingQtTaskModelTests
    task_model_test.cpp
    ../src/models/tasks_model.cpp
)
target_include_directories(SomethingQtTaskModelTests PRIVATE ../src)
target_compile_definitions(SomethingQtTaskModelTests PRIVATE
    SOMETHING_QT_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(SomethingQtTaskModelTests PRIVATE Qt6::Core Qt6::Gui Qt6::Test)
add_test(NAME SomethingQtTaskModelTests COMMAND SomethingQtTaskModelTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtTaskModelTests-results.txt,txt")

add_executable(SomethingQtCalendarDashboardTests
    calendar_dashboard_test.cpp
    ../src/application/application_lifecycle.cpp
    ../src/application/application_service_graph.cpp
    ../src/application/capability_registry.cpp
    ../src/application/operation_coordinator.cpp
    ../src/controllers/calendar_controller.cpp
    ../src/controllers/dashboard_controller.cpp
    ../src/domain/app_error.cpp
    ../src/domain/favorite_rules.cpp
    ../src/domain/task_date_rules.cpp
    ../src/domain/task_rules.cpp
    ../src/models/calendar_months_model.cpp
    ../src/models/dashboard_news_model.cpp
    ../src/models/tasks_model.cpp
    ../src/platform/profile_instance_lock.cpp
    ../src/providers/network_worker.cpp
    ../src/providers/provider_policy.cpp
    ../src/providers/provider_response_cache.cpp
    ../src/services/bounded_worker_pool.cpp
    ../src/services/calendar_service.cpp
    ../src/services/dashboard_service.cpp
    ../src/services/favorites_service.cpp
    ../src/services/preferences_service.cpp
    ../src/services/steam_artwork_store.cpp
    ../src/services/steam_artwork_cleanup.cpp
    ../src/services/steam_release_service.cpp
    ../src/services/task_service.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_scheduling.cpp
    ../src/storage/schema_migrator.cpp
    ../src/storage/storage_worker.cpp
)
target_include_directories(SomethingQtCalendarDashboardTests PRIVATE ../src)
target_link_libraries(SomethingQtCalendarDashboardTests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Network
    Qt6::Sql
    Qt6::Test
)
add_test(NAME SomethingQtCalendarDashboardTests COMMAND SomethingQtCalendarDashboardTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtCalendarDashboardTests-results.txt,txt")

add_executable(SomethingQtProviderInfrastructureTests
    provider_infrastructure_test.cpp
    provider_fixtures.qrc
    ../src/application/operation_coordinator.cpp
    ../src/domain/app_error.cpp
    ../src/providers/network_worker.cpp
    ../src/providers/provider_policy.cpp
    ../src/providers/provider_response_cache.cpp
    ../src/providers/provider_parsers.cpp
    ../src/providers/telegram_parser.cpp
    ../src/providers/youtube_parser.cpp
)
target_include_directories(SomethingQtProviderInfrastructureTests PRIVATE ../src)
target_link_libraries(SomethingQtProviderInfrastructureTests PRIVATE
    Qt6::Core
    Qt6::Network
    Qt6::Test
    lexbor_static
)
add_test(NAME SomethingQtProviderInfrastructureTests COMMAND SomethingQtProviderInfrastructureTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtProviderInfrastructureTests-results.txt,txt")

add_executable(SomethingQtFavoritesFeatureTests
    favorites_feature_test.cpp
    provider_fixtures.qrc
    ../src/application/application_lifecycle.cpp
    ../src/application/application_service_graph.cpp
    ../src/application/capability_registry.cpp
    ../src/application/operation_coordinator.cpp
    ../src/controllers/favorites_controller.cpp
    ../src/controllers/favorites_channel.cpp
    ../src/controllers/favorites_news_scan.cpp
    ../src/controllers/favorites_media.cpp
    ../src/models/dashboard_news_model.cpp
    ../src/platform/profile_instance_lock.cpp
    ../src/providers/network_worker.cpp
    ../src/providers/provider_image_provider.cpp
    ../src/providers/provider_response_cache.cpp
    ../src/services/bounded_worker_pool.cpp
    ../src/storage/storage_worker.cpp
    ../src/domain/app_error.cpp
    ../src/domain/favorite_rules.cpp
    ../src/domain/task_rules.cpp
    ../src/providers/provider_parsers.cpp
    ../src/providers/telegram_parser.cpp
    ../src/providers/youtube_parser.cpp
    ../src/providers/provider_policy.cpp
    ../src/services/favorites_service.cpp
    ../src/models/provider_items_model.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_scheduling.cpp
    ../src/storage/schema_migrator.cpp
)
target_include_directories(SomethingQtFavoritesFeatureTests PRIVATE ../src)
target_link_libraries(SomethingQtFavoritesFeatureTests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Network
    Qt6::Quick
    Qt6::Sql
    Qt6::Test
    lexbor_static
)
add_test(NAME SomethingQtFavoritesFeatureTests COMMAND SomethingQtFavoritesFeatureTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtFavoritesFeatureTests-results.txt,txt")

add_executable(SomethingQtWeatherCurrencyTests
    weather_currency_feature_test.cpp
    provider_fixtures.qrc
    ../src/application/application_lifecycle.cpp
    ../src/application/application_service_graph.cpp
    ../src/application/capability_registry.cpp
    ../src/application/operation_coordinator.cpp
    ../src/controllers/weather_controller.cpp
    ../src/controllers/currency_controller.cpp
    ../src/domain/app_error.cpp
    ../src/domain/task_rules.cpp
    ../src/domain/weather_currency.cpp
    ../src/domain/steam_game.cpp
    ../src/domain/steam_game_catalog.cpp
    ../src/models/currency_rates_model.cpp
    ../src/models/weather_comparison_model.cpp
    ../src/models/weather_forecast_model.cpp
    ../src/platform/location_provider.cpp
    ../src/platform/profile_instance_lock.cpp
    ../src/providers/weather_payload_parser.cpp
    ../src/providers/currency_payload_parser.cpp
    ../src/providers/steam_payload_parser.cpp
    ../src/providers/network_worker.cpp
    ../src/providers/provider_policy.cpp
    ../src/providers/provider_response_cache.cpp
    ../src/services/bounded_worker_pool.cpp
    ../src/services/currency_service.cpp
    ../src/services/weather_service.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_scheduling.cpp
    ../src/storage/schema_migrator.cpp
    ../src/storage/storage_worker.cpp
)
target_include_directories(SomethingQtWeatherCurrencyTests PRIVATE ../src)
target_link_libraries(SomethingQtWeatherCurrencyTests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Network
    Qt6::Sql
    Qt6::Test
)
add_test(NAME SomethingQtWeatherCurrencyTests COMMAND SomethingQtWeatherCurrencyTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtWeatherCurrencyTests-results.txt,txt")

add_executable(SomethingQtDesktopApplicationsTests
    desktop_applications_test.cpp
    ../src/domain/desktop_application_rules.cpp
    ../src/models/desktop_applications_model.cpp
    ../src/models/running_windows_model.cpp
    ../src/services/desktop_app_icon_store.cpp
)
target_include_directories(SomethingQtDesktopApplicationsTests PRIVATE ../src)
target_link_libraries(SomethingQtDesktopApplicationsTests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Test
)
add_test(NAME SomethingQtDesktopApplicationsTests COMMAND SomethingQtDesktopApplicationsTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtDesktopApplicationsTests-results.txt,txt")

add_executable(SomethingQtDesktopApplicationsControllerTests
    desktop_applications_controller_test.cpp
    ../src/models/desktop_application_categories_model.cpp
    ../src/application/application_lifecycle.cpp
    ../src/application/application_service_graph.cpp
    ../src/application/capability_registry.cpp
    ../src/application/operation_coordinator.cpp
    ../src/controllers/desktop_applications_controller.cpp
    ../src/controllers/desktop_applications_queries.cpp
    ../src/controllers/desktop_applications_actions.cpp
    ../src/domain/app_error.cpp
    ../src/domain/desktop_application_rules.cpp
    ../src/domain/task_rules.cpp
    ../src/models/desktop_applications_model.cpp
    ../src/platform/profile_instance_lock.cpp
    ../src/providers/network_worker.cpp
    ../src/providers/provider_policy.cpp
    ../src/providers/provider_response_cache.cpp
    ../src/providers/application_icon_image_provider.cpp
    ../src/services/bounded_worker_pool.cpp
    ../src/services/desktop_app_icon_store.cpp
    ../src/services/desktop_applications_service.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_scheduling.cpp
    ../src/storage/schema_migrator.cpp
    ../src/storage/storage_worker.cpp
)
target_include_directories(SomethingQtDesktopApplicationsControllerTests PRIVATE ../src)
target_link_libraries(SomethingQtDesktopApplicationsControllerTests PRIVATE
    Qt6::Core Qt6::Gui Qt6::Network Qt6::Quick Qt6::Sql Qt6::Test)
add_test(NAME SomethingQtDesktopApplicationsControllerTests COMMAND SomethingQtDesktopApplicationsControllerTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtDesktopApplicationsControllerTests-results.txt,txt")

add_executable(SomethingQtRunningApplicationsControllerTests
    running_applications_controller_test.cpp
    ../src/application/application_lifecycle.cpp
    ../src/application/application_service_graph.cpp
    ../src/application/capability_registry.cpp
    ../src/application/operation_coordinator.cpp
    ../src/controllers/running_applications_controller.cpp
    ../src/domain/app_error.cpp
    ../src/domain/task_rules.cpp
    ../src/models/running_windows_model.cpp
    ../src/platform/profile_instance_lock.cpp
    ../src/providers/network_worker.cpp
    ../src/providers/provider_policy.cpp
    ../src/providers/provider_response_cache.cpp
    ../src/services/bounded_worker_pool.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_scheduling.cpp
    ../src/storage/schema_migrator.cpp
    ../src/storage/storage_worker.cpp
)
target_include_directories(SomethingQtRunningApplicationsControllerTests PRIVATE ../src)
target_link_libraries(SomethingQtRunningApplicationsControllerTests PRIVATE
    Qt6::Core Qt6::Gui Qt6::Network Qt6::Quick Qt6::Sql Qt6::Test)
add_test(NAME SomethingQtRunningApplicationsControllerTests
         COMMAND SomethingQtRunningApplicationsControllerTests -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtRunningApplicationsControllerTests-results.txt,txt")

add_executable(SomethingQtSetupsFeatureTests
    setups_feature_test.cpp
    ../src/domain/app_error.cpp
    ../src/domain/desktop_application_rules.cpp
    ../src/domain/task_rules.cpp
    ../src/models/setups_model.cpp
    ../src/services/desktop_applications_service.cpp
    ../src/services/setup_icon_store.cpp
    ../src/services/setups_service.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_scheduling.cpp
    ../src/storage/schema_migrator.cpp
)
target_include_directories(SomethingQtSetupsFeatureTests PRIVATE ../src)
target_link_libraries(SomethingQtSetupsFeatureTests PRIVATE
    Qt6::Core Qt6::Gui Qt6::Sql Qt6::Test Qt6::Quick)
add_test(NAME SomethingQtSetupsFeatureTests COMMAND SomethingQtSetupsFeatureTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtSetupsFeatureTests-results.txt,txt")

add_executable(SomethingQtSetupsControllerTests
    setups_controller_test.cpp
    ../src/application/application_lifecycle.cpp
    ../src/application/application_service_graph.cpp
    ../src/application/capability_registry.cpp
    ../src/application/operation_coordinator.cpp
    ../src/controllers/setups_controller.cpp
    ../src/domain/app_error.cpp
    ../src/domain/desktop_application_rules.cpp
    ../src/domain/task_rules.cpp
    ../src/models/setups_model.cpp
    ../src/platform/profile_instance_lock.cpp
    ../src/providers/network_worker.cpp
    ../src/providers/provider_policy.cpp
    ../src/providers/provider_response_cache.cpp
    ../src/providers/setup_icon_image_provider.cpp
    ../src/services/bounded_worker_pool.cpp
    ../src/services/desktop_applications_service.cpp
    ../src/services/setup_icon_store.cpp
    ../src/services/setups_service.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_scheduling.cpp
    ../src/storage/schema_migrator.cpp
    ../src/storage/storage_worker.cpp
)
target_include_directories(SomethingQtSetupsControllerTests PRIVATE ../src)
target_link_libraries(SomethingQtSetupsControllerTests PRIVATE
    Qt6::Core Qt6::Gui Qt6::Network Qt6::Quick Qt6::Sql Qt6::Test)
add_test(NAME SomethingQtSetupsControllerTests COMMAND SomethingQtSetupsControllerTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtSetupsControllerTests-results.txt,txt")

add_executable(SomethingQtFileExplorerTests
    file_explorer_test.cpp
    ../src/domain/app_error.cpp
    ../src/platform/file_explorer_platform.cpp
    ../src/platform/file_explorer_shell.cpp
    ../src/services/file_explorer_service.cpp
)
target_include_directories(SomethingQtFileExplorerTests PRIVATE ../src)
target_link_libraries(SomethingQtFileExplorerTests PRIVATE Qt6::Core Qt6::Test)
if(WIN32)
    target_sources(SomethingQtFileExplorerTests PRIVATE ../src/platform/windows_app.manifest)
    target_link_libraries(SomethingQtFileExplorerTests PRIVATE shell32 ole32 uuid)
endif()
add_test(NAME SomethingQtFileExplorerTests COMMAND SomethingQtFileExplorerTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtFileExplorerTests-results.txt,txt")

add_executable(SomethingQtSteamFeatureTests
    steam_feature_test.cpp
    provider_fixtures.qrc
    ../src/domain/app_error.cpp
    ../src/domain/task_date_rules.cpp
    ../src/domain/task_rules.cpp
    ../src/domain/steam_game.cpp
    ../src/domain/steam_game_catalog.cpp
    ../src/domain/steam_release.cpp
    ../src/domain/weather_currency.cpp
    ../src/models/steam_games_model.cpp
    ../src/providers/weather_payload_parser.cpp
    ../src/providers/currency_payload_parser.cpp
    ../src/providers/steam_payload_parser.cpp
    ../src/providers/provider_policy.cpp
    ../src/providers/steam_game_catalog_provider.cpp
    ../src/providers/steam_release_provider.cpp
    ../src/providers/steam_artwork_image_provider.cpp
    ../src/services/calendar_service.cpp
    ../src/services/steam_artwork_store.cpp
    ../src/services/steam_artwork_cleanup.cpp
    ../src/services/steam_release_service.cpp
    ../src/services/steam_service.cpp
    ../src/services/task_service.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_scheduling.cpp
    ../src/storage/schema_migrator.cpp
)
target_include_directories(SomethingQtSteamFeatureTests PRIVATE ../src)
target_link_libraries(SomethingQtSteamFeatureTests PRIVATE
    Qt6::Core Qt6::Gui Qt6::Quick Qt6::Sql Qt6::Test)
add_test(NAME SomethingQtSteamFeatureTests COMMAND SomethingQtSteamFeatureTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtSteamFeatureTests-results.txt,txt")

add_executable(SomethingQtGameUpdatesTests
    game_updates_feature_test.cpp
    ../src/application/application_lifecycle.cpp
    ../src/application/application_service_graph.cpp
    ../src/application/capability_registry.cpp
    ../src/application/operation_coordinator.cpp
    ../src/controllers/steam_game_updates_controller.cpp
    ../src/controllers/steam_game_updates_refresh.cpp
    ../src/domain/app_error.cpp
    ../src/domain/task_date_rules.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_rules.cpp
    ../src/domain/task_scheduling.cpp
    ../src/domain/steam_game.cpp
    ../src/domain/steam_game_catalog.cpp
    ../src/domain/steam_game_updates.cpp
    ../src/domain/steam_release.cpp
    ../src/domain/weather_currency.cpp
    ../src/platform/profile_instance_lock.cpp
    ../src/providers/weather_payload_parser.cpp
    ../src/providers/currency_payload_parser.cpp
    ../src/providers/steam_payload_parser.cpp
    ../src/providers/network_worker.cpp
    ../src/providers/provider_policy.cpp
    ../src/providers/provider_response_cache.cpp
    ../src/providers/steam_news_parser.cpp
    ../src/providers/steam_news_provider.cpp
    ../src/providers/steam_game_catalog_provider.cpp
    ../src/providers/steam_release_provider.cpp
    ../src/services/bounded_worker_pool.cpp
    ../src/services/steam_artwork_store.cpp
    ../src/services/steam_artwork_cleanup.cpp
    ../src/services/steam_game_updates_service.cpp
    ../src/storage/schema_migrator.cpp
    ../src/storage/storage_worker.cpp
)
target_include_directories(SomethingQtGameUpdatesTests PRIVATE ../src)
target_link_libraries(SomethingQtGameUpdatesTests PRIVATE
    Qt6::Core Qt6::Gui Qt6::Network Qt6::Sql Qt6::Test lexbor_static)
add_test(NAME SomethingQtGameUpdatesTests COMMAND SomethingQtGameUpdatesTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtGameUpdatesTests-results.txt,txt")

add_executable(SomethingQtGameCollectionsTests
    game_collections_feature_test.cpp
    ../src/domain/app_error.cpp
    ../src/domain/task_date_rules.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_rules.cpp
    ../src/domain/task_scheduling.cpp
    ../src/domain/steam_game.cpp
    ../src/domain/steam_game_catalog.cpp
    ../src/domain/steam_collections.cpp
    ../src/domain/steam_release.cpp
    ../src/domain/steam_game_updates.cpp
    ../src/domain/weather_currency.cpp
    ../src/services/steam_artwork_store.cpp
    ../src/services/steam_artwork_cleanup.cpp
    ../src/services/steam_collections_service.cpp
    ../src/storage/schema_migrator.cpp
)
target_include_directories(SomethingQtGameCollectionsTests PRIVATE ../src)
target_link_libraries(SomethingQtGameCollectionsTests PRIVATE
    Qt6::Core Qt6::Gui Qt6::Sql Qt6::Test)
add_test(NAME SomethingQtGameCollectionsTests COMMAND SomethingQtGameCollectionsTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/SomethingQtGameCollectionsTests-results.txt,txt")
target_sources(SomethingQtGameCollectionsTests PRIVATE
    ../src/controllers/steam_games_controller.cpp
    ../src/controllers/steam_games_refresh.cpp
    ../src/controllers/steam_release_controller.cpp
    ../src/controllers/steam_release_snapshot.cpp
    ../src/models/steam_games_model.cpp
    ../src/models/steam_releases_model.cpp
    ../src/providers/steam_release_provider.cpp
    ../src/services/steam_service.cpp
    ../src/services/steam_release_service.cpp
    ../src/application/application_lifecycle.cpp
    ../src/application/application_service_graph.cpp
    ../src/application/capability_registry.cpp
    ../src/application/operation_coordinator.cpp
    ../src/controllers/steam_collections_controller.cpp
    ../src/controllers/steam_collections_artwork.cpp
    ../src/platform/profile_instance_lock.cpp
    ../src/providers/weather_payload_parser.cpp
    ../src/providers/currency_payload_parser.cpp
    ../src/providers/steam_payload_parser.cpp
    ../src/providers/network_worker.cpp
    ../src/providers/provider_policy.cpp
    ../src/providers/provider_response_cache.cpp
    ../src/providers/steam_game_catalog_provider.cpp
    ../src/services/bounded_worker_pool.cpp
    ../src/storage/storage_worker.cpp
)
target_link_libraries(SomethingQtGameCollectionsTests PRIVATE Qt6::Network)

add_executable(SomethingQtDataImportTests
    data_import_test.cpp
    ../src/application/application_lifecycle.cpp
    ../src/application/application_service_graph.cpp
    ../src/application/capability_registry.cpp
    ../src/application/operation_coordinator.cpp
    ../src/controllers/legacy_data_import_controller.cpp
    ../src/platform/profile_instance_lock.cpp
    ../src/providers/network_worker.cpp
    ../src/providers/provider_response_cache.cpp
    ../src/services/bounded_worker_pool.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_scheduling.cpp
    ../src/storage/storage_worker.cpp
    ../src/domain/app_error.cpp
    ../src/domain/favorite_rules.cpp
    ../src/domain/steam_game.cpp
    ../src/domain/steam_game_catalog.cpp
    ../src/domain/task_rules.cpp
    ../src/domain/desktop_application_rules.cpp
    ../src/domain/weather_currency.cpp
    ../src/providers/weather_payload_parser.cpp
    ../src/providers/currency_payload_parser.cpp
    ../src/providers/steam_payload_parser.cpp
    ../src/providers/provider_policy.cpp
    ../src/services/legacy_data_import_service.cpp
    ../src/services/legacy_import_snapshot.cpp
    ../src/services/legacy_import_normalization.cpp
    ../src/services/legacy_import_assets.cpp
    ../src/providers/wallpaper_image_provider.cpp
    ../src/providers/application_icon_image_provider.cpp
    ../src/providers/setup_icon_image_provider.cpp
    ../src/providers/steam_artwork_image_provider.cpp
    ../src/storage/data_import_repository.cpp
    ../src/storage/schema_migrator.cpp
)
target_include_directories(SomethingQtDataImportTests PRIVATE ../src)
target_link_libraries(SomethingQtDataImportTests PRIVATE Qt6::Core Qt6::Gui Qt6::Quick Qt6::Network Qt6::Sql Qt6::Test)
add_test(NAME SomethingQtDataImportTests COMMAND SomethingQtDataImportTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/data-import-results.txt,txt")

foreach(storage_test IN ITEMS
    SomethingQtApplicationCommandTests SomethingQtConsolePhaseThreeTests
    SomethingQtLifecycleTests SomethingQtStorageTests SomethingQtTaskHistoryTests
    SomethingQtCalendarDashboardTests SomethingQtFavoritesFeatureTests
    SomethingQtWeatherCurrencyTests SomethingQtDesktopApplicationsControllerTests
    SomethingQtRunningApplicationsControllerTests SomethingQtSetupsFeatureTests
    SomethingQtSetupsControllerTests SomethingQtSteamFeatureTests
    SomethingQtGameUpdatesTests SomethingQtGameCollectionsTests SomethingQtDataImportTests
)
    target_link_libraries(${storage_test} PRIVATE SomethingQtTestRepositories)
endforeach()

add_executable(SomethingQtApplicationUsageTests
    application_usage_feature_test.cpp
    ../src/domain/application_usage_time.cpp
    ../src/storage/schema_migrator.cpp
)
target_include_directories(SomethingQtApplicationUsageTests PRIVATE ../src)
target_link_libraries(SomethingQtApplicationUsageTests PRIVATE
    Qt6::Core Qt6::Sql Qt6::Test SomethingQtTestRepositories)
add_test(NAME SomethingQtApplicationUsageTests COMMAND SomethingQtApplicationUsageTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/application-usage-results.txt,txt")

add_executable(SomethingQtAutomationUsageControllerIntegrationTests
    automation_usage_controller_integration_test.cpp
    ../src/platform/application_usage_platform.h
    ../src/platform/application_usage_platform.cpp
    ../src/platform/application_usage_observation.cpp
    ../src/platform/desktop_applications_platform.cpp
    ../src/platform/window_enumeration.cpp
    ../src/application/application_lifecycle.cpp
    ../src/application/application_service_graph.cpp
    ../src/application/capability_registry.cpp
    ../src/application/operation_coordinator.cpp
    ../src/controllers/application_controller.cpp
    ../src/controllers/automation_controller.cpp
    ../src/controllers/automation_events.cpp
    ../src/controllers/automation_projection.cpp
    ../src/controllers/application_usage_controller.cpp
    ../src/controllers/background_controller.cpp
    ../src/platform/windows_startup.cpp
    ../src/domain/app_error.cpp
    ../src/domain/desktop_application_rules.cpp
    ../src/domain/task_date_rules.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_rules.cpp
    ../src/domain/task_scheduling.cpp
    ../src/platform/profile_instance_lock.cpp
    ../src/providers/network_worker.cpp
    ../src/providers/provider_policy.cpp
    ../src/providers/provider_response_cache.cpp
    ../src/services/application_mutation_workflow.cpp
    ../src/services/automation_action_dispatcher.cpp
    ../src/services/application_usage_service.cpp
    ../src/domain/application_usage_time.cpp
    ../src/services/automation_execution_service.cpp
    ../src/services/bounded_worker_pool.cpp
    ../src/services/desktop_applications_service.cpp
    ../src/services/preferences_service.cpp
    ../src/services/setups_service.cpp
    ../src/services/setup_icon_store.cpp
    ../src/services/task_service.cpp
    ../src/storage/schema_migrator.cpp
    ../src/storage/storage_worker.cpp
)
target_include_directories(SomethingQtAutomationUsageControllerIntegrationTests PRIVATE ../src)
target_link_libraries(SomethingQtAutomationUsageControllerIntegrationTests PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Quick Qt6::Sql Qt6::Test
    SomethingQtTestRepositories)
if(WIN32)
    target_link_libraries(SomethingQtAutomationUsageControllerIntegrationTests PRIVATE
        dwmapi shell32 user32 gdi32 ole32 uuid)
endif()
add_test(NAME SomethingQtAutomationUsageControllerIntegrationTests
    COMMAND SomethingQtAutomationUsageControllerIntegrationTests
        -o "${CMAKE_CURRENT_BINARY_DIR}/automation-usage-controller-results.txt,txt")
set_tests_properties(SomethingQtAutomationUsageControllerIntegrationTests PROPERTIES TIMEOUT 60)

add_executable(SomethingQtUniversalSearchDomainTests
    universal_search_test.cpp
    ../src/domain/universal_search.cpp
    ../src/application/route_catalog.cpp
)
target_include_directories(SomethingQtUniversalSearchDomainTests PRIVATE ../src)
target_link_libraries(SomethingQtUniversalSearchDomainTests PRIVATE Qt6::Core Qt6::Test)
add_test(NAME SomethingQtUniversalSearchDomainTests COMMAND SomethingQtUniversalSearchDomainTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/universal-search-domain-results.txt,txt")

add_executable(SomethingQtUniversalSearchRepositoryTests
    universal_search_repository_test.cpp
    ../src/domain/app_error.cpp
    ../src/domain/task_history.cpp
    ../src/domain/task_rules.cpp
    ../src/domain/task_scheduling.cpp
    ../src/storage/schema_migrator.cpp
)
target_include_directories(SomethingQtUniversalSearchRepositoryTests PRIVATE ../src)
target_link_libraries(SomethingQtUniversalSearchRepositoryTests PRIVATE
    Qt6::Core Qt6::Sql Qt6::Test SomethingQtTestRepositories)
add_test(NAME SomethingQtUniversalSearchRepositoryTests COMMAND SomethingQtUniversalSearchRepositoryTests
    -o "${CMAKE_CURRENT_BINARY_DIR}/universal-search-repository-results.txt,txt")
