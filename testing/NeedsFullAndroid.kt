package com.example.testing // change to your package, then pass this FQCN to `droidcrate test --annotation`

/**
 * Marks instrumented tests that need real Android, not droidsim:
 * runtime-permission dialogs, deep links, WebView, several processes,
 * cross-package UI Automator, network toggles, background/lifecycle.
 *
 * `droidcrate test` runs these on the native backend and everything else on droidsim.
 * Put it on a test method or a whole test class.
 */
@Retention(AnnotationRetention.RUNTIME)
@Target(AnnotationTarget.CLASS, AnnotationTarget.FUNCTION)
annotation class NeedsFullAndroid
