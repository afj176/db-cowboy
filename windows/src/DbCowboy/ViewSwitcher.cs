using System.Collections.ObjectModel;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Windows.System;

namespace DbCowboy;

// Page modes are a native menu, not document tabs. All content stays mounted so
// changing modes preserves editors, scroll position and in-flight work.
public sealed record ViewOption { public string Header { get; init; } = "View"; public FrameworkElement? Content { get; init; } }

public sealed class ViewSwitcher : UserControl
{
    readonly DropDownButton selector = new() { HorizontalAlignment = HorizontalAlignment.Left, Padding = new Thickness(14,9,14,9) };
    readonly MenuFlyout menu = new() { Placement=Microsoft.UI.Xaml.Controls.Primitives.FlyoutPlacementMode.BottomEdgeAlignedLeft };
    readonly Grid host = new();
    readonly StackPanel segments = new() { Orientation=Orientation.Horizontal, Spacing=2 };
    readonly ScrollViewer segmentScroll;
    readonly Border track;
    bool useSegments=true;
    bool selectorVisible=true;
    public bool SelectorVisible {get=>selectorVisible;set{selectorVisible=value;Render();}}
    public bool UseSegments { get => useSegments; set { useSegments=value; Render(); } }
    int selected = -1;
    public ObservableCollection<ViewOption> Items { get; } = [];
    public event EventHandler? SelectionChanged;
    public int SelectedIndex
    {
        get => selected;
        set
        {
            int next = Items.Count == 0 ? -1 : Math.Clamp(value,0,Items.Count-1);
            if (next == selected) return;
            selected = next; Render(); SelectionChanged?.Invoke(this,EventArgs.Empty);
        }
    }
    public ViewSwitcher()
    {
        var layout=new Grid {RowSpacing=12}; Content=layout;
        layout.RowDefinitions.Add(new() { Height=GridLength.Auto });
        layout.RowDefinitions.Add(new() { Height=new GridLength(1,GridUnitType.Star) });
        selector.Flyout=menu; layout.Children.Add(selector); Grid.SetRow(host,1); layout.Children.Add(host);
        // The segmented control: a sunken track with the selected segment raised on it (Trail Map tokens).
        track=BrandUi.Themed(new Border{Child=segments,Padding=new Thickness(3),CornerRadius=new CornerRadius(10),HorizontalAlignment=HorizontalAlignment.Left},
            (t,dark)=>{if(BrandUi.HighContrast){t.ClearValue(Border.BackgroundProperty);t.BorderThickness=new Thickness(1);t.BorderBrush=new Microsoft.UI.Xaml.Media.SolidColorBrush(new Windows.UI.ViewManagement.UISettings().UIElementColor(Windows.UI.ViewManagement.UIElementType.WindowText));}else{t.BorderThickness=new Thickness(0);t.Background=new Microsoft.UI.Xaml.Media.SolidColorBrush(Trail.Of(dark).Track);}});
        segmentScroll=new ScrollViewer {Content=track,HorizontalScrollBarVisibility=ScrollBarVisibility.Auto,VerticalScrollBarVisibility=ScrollBarVisibility.Disabled,Visibility=Visibility.Collapsed};
        layout.Children.Add(segmentScroll);
        ToolTipService.SetToolTip(selector,"Change view");
        ActualThemeChanged+=(_,_)=>Render();
        Items.CollectionChanged+=(_,_)=>
        {
            host.Children.Clear();
            foreach(var item in Items)
                if(item.Content is FrameworkElement content)host.Children.Add(content);
            if(selected<0&&Items.Count>0)SelectedIndex=0;
            else { if(selected>=Items.Count)SelectedIndex=Items.Count-1; Render(); }
            host.Visibility=host.Children.Count==0?Visibility.Collapsed:Visibility.Visible;
            layout.RowDefinitions[1].Height=host.Children.Count==0?GridLength.Auto:new GridLength(1,GridUnitType.Star);
        };
        foreach(bool reverse in new[]{false,true})
        {
            var shortcut=new KeyboardAccelerator {Key=VirtualKey.Tab,Modifiers=VirtualKeyModifiers.Control|(reverse?VirtualKeyModifiers.Shift:VirtualKeyModifiers.None)};
            shortcut.Invoked+=(_,e)=>{if(Items.Count>1){SelectedIndex=(selected+(reverse?Items.Count-1:1))%Items.Count;e.Handled=true;FocusSelector();}};
            KeyboardAccelerators.Add(shortcut);
        }
    }
    public void FocusSelector(){if(useSegments&&selected>=0&&selected<segments.Children.Count)((Control)segments.Children[selected]).Focus(FocusState.Keyboard);else if(selectorVisible)selector.Focus(FocusState.Keyboard);}
    void Render()
    {
        selector.Visibility=!selectorVisible||useSegments?Visibility.Collapsed:Visibility.Visible;
        segmentScroll.Visibility=selectorVisible&&useSegments?Visibility.Visible:Visibility.Collapsed;
        segments.Children.Clear();
        menu.Items.Clear();
        for(int i=0;i<Items.Count;i++)
        {
            var item=Items[i]; int index=i;
            string label=Convert.ToString(item.Header)??"View";
            var option=new RadioMenuFlyoutItem { Text=label,IsChecked=i==selected };
            option.Click+=(_,_)=>SelectedIndex=index;menu.Items.Add(option);
            var segment=new Button {Content=label,Padding=new Thickness(12,0,12,0),Height=32,MinWidth=0,CornerRadius=new CornerRadius(8),FontSize=13,FontWeight=Microsoft.UI.Text.FontWeights.SemiBold,BorderThickness=new Thickness(0)};
            void Colors(){
                string[] keys=["ButtonBackground","ButtonBackgroundPointerOver","ButtonBackgroundPressed","ButtonForeground","ButtonForegroundPointerOver","ButtonForegroundPressed","ButtonBorderBrush","ButtonBorderBrushPointerOver","ButtonBorderBrushPressed"];
                if(BrandUi.HighContrast){foreach(var key in keys)segment.Resources.Remove(key);segment.ClearValue(Control.BackgroundProperty);segment.ClearValue(Control.ForegroundProperty);segment.ClearValue(Control.BorderBrushProperty);return;}
                var tokens=Trail.Of(segment.ActualTheme==ElementTheme.Dark);
                Microsoft.UI.Xaml.Media.SolidColorBrush B(Windows.UI.Color c)=>new(c);
                var clear=B(Microsoft.UI.Colors.Transparent);
                bool on=index==selected;
                foreach(var key in keys)
                {
                    if(key.Contains("Foreground"))BrandUi.SetBrush(segment.Resources,key,on||key.Contains("PointerOver")?tokens.Ink:tokens.Ink2);
                    else if(key.Contains("BorderBrush"))BrandUi.SetBrush(segment.Resources,key,Microsoft.UI.Colors.Transparent);
                    else BrandUi.SetBrush(segment.Resources,key,on?tokens.TrackSelected:key.Contains("PointerOver")?BrandUi.Fade(tokens.TrackSelected,120):Microsoft.UI.Colors.Transparent);
                }
                segment.Background=on?B(tokens.TrackSelected):clear;segment.Foreground=B(on?tokens.Ink:tokens.Ink2);
            }
            segment.Loaded+=(_,_)=>Colors();segment.ActualThemeChanged+=(_,_)=>Colors();Colors();
            AutomationProperties.SetName(segment,label+" view"+(i==selected?", selected":""));
            segment.Click+=(_,_)=>{SelectedIndex=index;FocusSelector();};segments.Children.Add(segment);
            if(item.Content is FrameworkElement content)content.Visibility=i==selected?Visibility.Visible:Visibility.Collapsed;
        }
        string title=selected>=0?Convert.ToString(Items[selected].Header)??"View":"Choose view";
        selector.Content=new TextBlock {Text=title,FontSize=18,FontWeight=Microsoft.UI.Text.FontWeights.SemiBold,TextTrimming=TextTrimming.CharacterEllipsis,MaxWidth=300};
        AutomationProperties.SetName(selector,title+" · Change view");
        selector.IsEnabled=Items.Count>1;
    }
}
