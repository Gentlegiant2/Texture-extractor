package com.gentlegiant2.textureextractor

/** Turns the shot positions (cm, right and up as seen on screen) into the ratings and hints shown to the user. */
class Coverage(private val shots: List<Pair<Double, Double>>) {
    companion object { const val RECOMMENDED = 20 }

    private val side = 2.0
    private val counts: Map<String, Int> = run {
        val (ox, oy) = shots.firstOrNull() ?: (0.0 to 0.0)
        mapOf(
            "left" to shots.count { it.first - ox < -side },
            "right" to shots.count { it.first - ox > side },
            "up" to shots.count { it.second - oy > side },
            "down" to shots.count { it.second - oy < -side },
        )
    }
    private val sides = counts.values.count { it > 0 }

    val normals = when {
        shots.size < 3 || sides < 2 -> "poor"
        shots.size < 10 || sides < 3 -> "fair"
        shots.size < RECOMMENDED || sides < 4 -> "good"
        else -> "great"
    }
    val resolution = when {
        shots.size < 3 -> "basic"
        shots.size < 10 -> "fair"
        shots.size < RECOMMENDED -> "good"
        else -> "great"
    }
    val hint = when {
        shots.isEmpty() -> "Aim at the texture and hold still"
        shots.size >= RECOMMENDED && sides == 4 -> "Good enough. Finish, or keep going"
        else -> "Next: a little ${counts.minByOrNull { it.value }!!.key}"
    }
}
