package com.gentlegiant2.textureextractor

/** How far away to scan and what one shot covers there, in cm as seen on screen. */
enum class ScanMode(
    val title: String,
    val distance: Double, val nearest: Double, val farthest: Double,
    val halfWidth: Double, val halfHeight: Double,
    /** Least movement between automatic shots. */
    val step: Double,
    /** Farther than this from every other shot, a new one may not join on. */
    val reach: Double,
    /** Photos farther apart than this overlap too little for fine detail. */
    val spacing: Double,
    /** Around the middle of a sweep frame, how far the flash's reflection tells something about the surface. */
    val brush: Double,
) {
    /** The main lens. */
    NORMAL("Normal", 15.0, 12.0, 19.0, 8.1, 10.8, 2.0, 7.0, 4.5, 1.7),
    /** The ultrawide lens, which can focus much closer. */
    CLOSE("Close-up", 5.0, 4.4, 6.5, 4.7, 6.2, 1.0, 4.0, 2.5, 0.7),
}
