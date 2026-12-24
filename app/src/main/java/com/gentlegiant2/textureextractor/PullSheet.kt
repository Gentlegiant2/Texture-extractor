package com.gentlegiant2.textureextractor

import android.animation.ValueAnimator
import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Rect
import android.graphics.RectF
import android.view.Gravity
import android.view.MotionEvent
import android.view.VelocityTracker
import android.view.View
import android.view.ViewConfiguration
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.WindowInsets
import android.widget.LinearLayout
import kotlin.math.abs

/**
 * A panel at the bottom of the screen with a handle on top. Swipe it down to tuck it away until only a little tab shows,
 * and pull the tab up (or tap it) to bring it back. `moved` is told how much of the screen the panel covers.
 */
@SuppressLint("ViewConstructor", "ClickableViewAccessibility")
class PullSheet(context: Context, private val body: View, private val moved: (Int) -> Unit) : LinearLayout(context) {
    var tucked = false
        private set
    private val slop = ViewConfiguration.get(context).scaledTouchSlop
    private val tab = Tab(context)
    private var downX = 0f
    private var downY = 0f
    private var from = 0f
    private var dragging = false
    private var speed: VelocityTracker? = null
    private var slide: ValueAnimator? = null
    /** A scrolling part of the panel. While it is scrolled down, swiping it scrolls back instead of pulling the panel. */
    var scroller: View? = null
    private var scrolling = false

    init {
        orientation = VERTICAL
        gravity = Gravity.CENTER_HORIZONTAL
        tab.isClickable = true
        tab.isFocusable = true
        tab.contentDescription = "Hide menu"
        tab.setOnClickListener { tuck(!tucked) }
        addView(tab, LayoutParams(MATCH_PARENT, dp(22)))
        addView(body, LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = -dp(1) })
        // The tab is drawn last, over the panel's top line.
        setChildrenDrawingOrderEnabled(true)
    }

    override fun getChildDrawingOrder(childCount: Int, i: Int) = childCount - 1 - i

    /** Makes sliders wait to see which way a finger goes before they follow it. */
    override fun shouldDelayChildPressedState() = true

    private fun bar() = rootWindowInsets?.getInsets(WindowInsets.Type.systemBars())?.bottom ?: 0

    /** How far down the panel goes when tucked away: the tab stays just above the navigation bar. */
    private fun reach() = (height - tab.height - bar()).coerceAtLeast(0).toFloat()

    private fun place(y: Float) {
        translationY = y
        val most = reach()
        val open = if (most > 0) (1 - y / most).coerceIn(0f, 1f) else 1f
        // The handle stays wide for most of the way and narrows to a tab as the panel disappears.
        tab.wide = (open * 4).coerceAtMost(1f)
        // Cut off where it would otherwise end up showing behind the navigation bar.
        body.clipBounds = if (y <= 0f) null
        else Rect(0, 0, body.width, (height - body.top - y - bar() * (1 - open)).toInt().coerceAtLeast(0))
        body.visibility = if (open > 0.001f) View.VISIBLE else View.INVISIBLE
        moved((body.height * open).toInt())
    }

    fun tuck(away: Boolean, animate: Boolean = true) {
        tucked = away
        tab.contentDescription = if (away) "Show menu" else "Hide menu"
        slide?.cancel()
        val to = if (away) reach() else 0f
        if (!animate) {
            place(to)
            return
        }
        slide = ValueAnimator.ofFloat(translationY, to).apply {
            duration = 200
            addUpdateListener { place(it.animatedValue as Float) }
            start()
        }
    }

    override fun onLayout(changed: Boolean, l: Int, t: Int, r: Int, b: Int) {
        super.onLayout(changed, l, t, r, b)
        if (!dragging && slide?.isRunning != true) place(if (tucked) reach() else 0f)
    }

    private fun press(e: MotionEvent) {
        slide?.cancel()
        downX = e.rawX
        downY = e.rawY
        dragging = false
        scrolling = scroller?.let {
            val at = IntArray(2)
            it.getLocationOnScreen(at)
            e.rawY >= at[1] && it.canScrollVertically(-1)
        } == true
        speed?.recycle()
        speed = VelocityTracker.obtain()
        track(e)
    }

    /** Speed is measured on the screen, because the panel itself moves under the finger. */
    private fun track(e: MotionEvent) {
        val on = MotionEvent.obtain(e)
        on.setLocation(e.rawX, e.rawY)
        speed?.addMovement(on)
        on.recycle()
    }

    private fun startsDrag(e: MotionEvent): Boolean {
        val dx = e.rawX - downX
        val dy = e.rawY - downY
        if (scrolling || abs(dy) <= slop || abs(dy) <= abs(dx) || (dy > 0) == tucked) return false
        downY = e.rawY
        from = translationY
        parent.requestDisallowInterceptTouchEvent(true)
        return true
    }

    override fun onInterceptTouchEvent(e: MotionEvent): Boolean {
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> press(e)
            MotionEvent.ACTION_MOVE -> {
                track(e)
                if (!dragging) dragging = startsDrag(e)
            }
        }
        return dragging
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                // The room beside the tab belongs to the picture behind.
                val beside = e.y < body.top && abs(e.x - width / 2f) > tab.half()
                if (beside || (tucked && e.y >= body.top)) return false
                press(e)
            }
            MotionEvent.ACTION_MOVE -> {
                track(e)
                if (!dragging) dragging = startsDrag(e)
                if (dragging) place((from + e.rawY - downY).coerceIn(0f, reach()))
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                if (dragging) {
                    track(e)
                    speed?.computeCurrentVelocity(1000)
                    val down = speed?.yVelocity ?: 0f
                    dragging = false
                    // A flick decides by itself, otherwise the nearer end wins.
                    tuck(if (abs(down) > dp(400)) down > 0 else translationY > reach() / 2)
                }
                speed?.recycle()
                speed = null
            }
        }
        return true
    }

    /** The top edge of the panel. Only what it draws can be touched. */
    private class Tab(context: Context) : View(context) {
        /** 1 is as wide as the panel, 0 a small tab. */
        var wide = 1f
            set(value) {
                if (field != value) invalidate()
                field = value
            }
        private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
        private val box = RectF()

        fun half() = (dp(96) + (width - dp(96)) * wide) / 2

        override fun onDraw(canvas: Canvas) {
            val middle = width / 2f
            val line = dp(1).toFloat()
            val corner = dp(14) + dp(10) * wide
            // Reaching below the view cuts the bottom corners off, so it runs into the panel.
            box.set(middle - half() + line / 2, line / 2, middle + half() - line / 2, height + corner * 2)
            paint.style = Paint.Style.FILL
            paint.color = Ui.SURFACE
            canvas.drawRoundRect(box, corner, corner, paint)
            paint.style = Paint.Style.STROKE
            paint.strokeWidth = line
            paint.color = Ui.RAISED
            canvas.drawRoundRect(box, corner, corner, paint)
            paint.style = Paint.Style.FILL
            paint.color = Ui.DIM
            box.set(middle - dp(18), height / 2f - dp(2), middle + dp(18), height / 2f + dp(2))
            canvas.drawRoundRect(box, dp(2).toFloat(), dp(2).toFloat(), paint)
        }

        @SuppressLint("ClickableViewAccessibility")
        override fun onTouchEvent(e: MotionEvent): Boolean {
            if (e.actionMasked == MotionEvent.ACTION_DOWN && abs(e.x - width / 2f) > half()) return false
            return super.onTouchEvent(e)
        }
    }
}
