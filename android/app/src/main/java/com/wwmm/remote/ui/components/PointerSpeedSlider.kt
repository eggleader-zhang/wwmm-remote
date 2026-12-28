package com.wwmm.remote.ui.components

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.wwmm.remote.core.PointerSpeed
import com.wwmm.remote.ui.theme.LocalWwmmColors
import java.util.Locale
import kotlin.math.roundToInt

/** 拖动只刷新当前倍率，松手、键盘调整结束或恢复默认时才写入偏好。 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun PointerSpeedSlider(label: String, percent: Int, default: Int, onCommit: (Int) -> Unit) {
    val colors = LocalWwmmColors.current
    var draft by remember(percent) { mutableIntStateOf(percent) }
    val valueLabel = remember(draft) { String.format(Locale.ROOT, "%.2f×", draft / 100f) }
    val changed = draft != default
    Column {
        Row(Modifier.fillMaxWidth().heightIn(min = 28.dp), verticalAlignment = Alignment.CenterVertically) {
            Text(label, color = colors.textPrimary, fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
            Spacer(Modifier.width(12.dp))
            Box(
                Modifier.widthIn(min = 55.dp).heightIn(min = 23.dp)
                    .background(colors.sliderValueBg, RoundedCornerShape(7.dp)),
                contentAlignment = Alignment.Center
            ) {
                Text(valueLabel, color = colors.primary, fontSize = 12.sp,
                    fontWeight = FontWeight.SemiBold, fontFamily = FontFamily.Monospace)
            }
            Spacer(Modifier.weight(1f))
            Box(
                Modifier.widthIn(min = 68.dp).heightIn(min = 28.dp)
                    .semantics { contentDescription = label + "恢复默认" }
                    .clickable(enabled = changed) {
                        draft = default
                        onCommit(default)
                    },
                contentAlignment = Alignment.Center
            ) {
                Text("恢复默认", color = if (changed) colors.primary else colors.textSecondary, fontSize = 12.sp)
            }
        }
        Row(
            Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(4.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            Text("0.25×", color = colors.textSecondary, fontFamily = FontFamily.Monospace, fontSize = 11.sp)
            Slider(
                modifier = Modifier.weight(1f).height(48.dp).semantics {
                    contentDescription = label
                    stateDescription = valueLabel
                },
                value = draft.toFloat(),
                valueRange = PointerSpeed.MIN.toFloat()..PointerSpeed.MAX.toFloat(),
                steps = (PointerSpeed.MAX - PointerSpeed.MIN) / PointerSpeed.STEP - 1,
                onValueChange = { draft = (it / PointerSpeed.STEP).roundToInt() * PointerSpeed.STEP },
                onValueChangeFinished = { if (draft != percent) onCommit(draft) },
                thumb = {
                    Box(Modifier.size(20.dp).background(colors.sliderActive, CircleShape), Alignment.Center) {
                        Box(Modifier.size(8.dp).background(colors.surface, CircleShape))
                    }
                },
                track = {
                    Canvas(Modifier.fillMaxWidth().height(5.dp)) {
                        val fraction = (draft - PointerSpeed.MIN).toFloat() / (PointerSpeed.MAX - PointerSpeed.MIN)
                        val start = Offset(0f, center.y)
                        drawLine(colors.sliderTrack, start, Offset(size.width, center.y), size.height, StrokeCap.Round)
                        drawLine(colors.sliderActive, start, Offset(size.width * fraction, center.y), size.height, StrokeCap.Round)
                    }
                }
            )
            Text("1.50×", color = colors.textSecondary, fontFamily = FontFamily.Monospace, fontSize = 11.sp)
        }
    }
}
